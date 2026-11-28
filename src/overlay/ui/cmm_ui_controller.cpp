// CMM 悬浮菜单 UI 控制器实现：输入处理、布局计算与逐帧渲染调度
// CMM overlay menu UI controller implementation: input handling, layout computation and per-frame render orchestration
#include "cmm_ui_controller.h"
#include "cmm_ui_widgets.h"
#include "../cmm_font_loader.h"
#include "../cmm_key_icons.h"
#include "../cmm_overlay_assets.h"
#include "../../bridge/cmm_i18n.h"
#include "../../core/cmm_config.h"
#include "crimson_mod_menu.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>

namespace cmm::ui {

// 初始化控制器：保存 DirectWrite 工厂与模块句柄，并加载字体与贴图资源
// Initialize the controller: store the DirectWrite factory and module handle, then load fonts and sprite assets
bool UiController::Initialize(ID2D1RenderTarget* dc, IDWriteFactory* dwriteFactory, HMODULE selfModule) {
    m_dwriteFactory = dwriteFactory;
    m_selfModule = selfModule;
    FontLoader::Instance().Initialize(selfModule, dwriteFactory);
    OverlayAssets::Instance().LoadResources(dc, selfModule);
    return true;
}

// 释放控制器持有的主题资源、贴图资源与 COM 引用
// Release theme resources, sprite assets and COM references held by the controller
void UiController::Release() {
    m_theme.Release();
    OverlayAssets::Instance().ReleaseResources();
    m_dwriteFactory = nullptr;
}

// 菜单打开时调用：记录打开动画起始时间并重置所有瞬时交互/弹窗/拖拽状态
// Called when the menu opens: record the open-animation start tick and reset all transient modal/edit/drag states
void UiController::NotifyOpened() {
    m_model.openAnimStartTick = GetTickCount64();
    // 关闭淡出途中重新打开时保持当前进度继续淡入，避免亮度跳变
    // When reopened mid fade-out keep the current progress so brightness never jumps
    if (!m_model.isClosing) m_model.fadeProgress = 0.0f;
    m_model.fadeLastTick = 0;
    m_model.isClosing = false;
    m_model.closeAnimStartTick = 0;
    m_model.animModalPrevMask = 0;
    m_model.isDraggingSlider = false;
    m_model.draggedRowIndex = SIZE_MAX;
    m_model.isDraggingScrollbar = false;
    m_model.isDraggingTextSel = false;
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    m_model.savePrompt.active = false;
    m_model.confirmModal.active = false;
    m_model.fileBrowser.active = false;
    m_model.fileBrowser.editingFileName = false;
    m_model.fileBrowser.isDraggingScrollbar = false;
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.multilineModal.active = false;
}

// 菜单关闭时调用：记录关闭淡出动画起始节拍（若已在淡出中则保持当前进度，避免重复触发导致闪烁）
// Called when the menu begins closing: record the close fade-out start tick (idempotent if already closing so progress never resets)
void UiController::NotifyClosing() {
    if (!m_model.isClosing) {
        m_model.isClosing = true;
        m_model.closeAnimStartTick = GetTickCount64();
        m_model.fadeLastTick = m_model.closeAnimStartTick;
    }
    m_model.isDraggingSlider = false;
    m_model.draggedRowIndex = SIZE_MAX;
    m_model.isDraggingScrollbar = false;
    m_model.isDraggingTextSel = false;
}

// 强制直接从详情页返回模组列表（不触发弹窗，供保存/丢弃后调用）
// Forcibly return from the detail page to the mod list directly (bypassing prompt, used after save/discard)
void UiController::ReturnToModListDirect() {
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    m_model.inDetail = false;
    m_model.selectedRowIndex = m_model.savedListIndex;
    m_model.scrollOffset = 0.0f;
    m_model.targetScrollOffset = 0.0f;
}

// 从详情页返回模组列表：若存在未保存修改且未开启自动保存，弹出保存询问模态框
// Return from the detail page to the mod list: if unsaved changes exist without auto-save, trigger the save prompt modal
void UiController::ReturnToModList() {
    CancelTextEdit();
    if (m_model.capturingRowIndex != SIZE_MAX) {
        OverlayInput::Instance().CancelKeybindCapture();
        m_model.capturingRowIndex = SIZE_MAX;
    }
    if (m_model.inDetail) {
        // 未保存修改拦截：弹出保存询问模态框
        // Intercept unsaved changes: trigger save prompt modal
        if (!HostConfigStore::Instance().GetSnapshot().auto_save &&
            ModRegistry::Instance().HasUnsavedChanges(m_model.activeModIndex)) {
            m_model.savePrompt.active = true;
            m_model.savePrompt.exitTarget = SavePromptExitTarget::ReturnToModList;
            m_model.savePrompt.selectedButton = 0;
            return;
        }
        AutoSaveActiveMod();
        ReturnToModListDirect();
    }
}

// 若开启了自动保存，则保存当前模组并请求异步写盘
// Save the current mod and request an async write when auto-save is enabled
void UiController::AutoSaveActiveMod() {
    if (!m_model.inDetail) return;
    if (!HostConfigStore::Instance().GetSnapshot().auto_save) return;
    ModRegistry::Instance().SaveMod(m_model.activeModIndex);
    HostConfigStore::Instance().RequestAsyncSave();
}

// 静默保存所有模组（关闭菜单时调用），随后请求一次异步写盘
// Silently save every mod (called when the menu closes), then request one async write
void UiController::SaveAllModsSilent() {
    const auto mods = ModRegistry::Instance().GetModsSnapshot();
    for (std::size_t i = 0; i < mods.size(); ++i) {
        // 遍历全部模组逐个保存
        // Iterate over all mods and save each one
        ModRegistry::Instance().SaveMod(i);
    }
    HostConfigStore::Instance().RequestAsyncSave();
}

// 执行保存提示弹窗的指定选项（0=保存, 1=不保存, 2=取消）；返回 false 表示关闭菜单
// Execute the selected save-prompt choice (0=Save, 1=Discard, 2=Cancel); returns false to close the menu
bool UiController::ExecuteSavePromptChoice(int choice) {
    const auto target = m_model.savePrompt.exitTarget;
    m_model.savePrompt.active = false;
    if (choice == 0) {
        // 保存当前模组并执行退出目标
        // Save the current mod and execute the exit target
        ModRegistry::Instance().SaveMod(m_model.activeModIndex);
        HostConfigStore::Instance().RequestAsyncSave();
        if (target == SavePromptExitTarget::CloseMenu) return false;
        ReturnToModListDirect();
    } else if (choice == 1) {
        // 丢弃当前模组未保存修改并执行退出目标
        // Discard unsaved changes for the current mod and execute the exit target
        ModRegistry::Instance().DiscardModChanges(m_model.activeModIndex);
        if (target == SavePromptExitTarget::CloseMenu) return false;
        ReturnToModListDirect();
    }
    // choice == 2 为取消，保留在当前页面
    // choice == 2 is cancel; remain on the current page
    return true;
}

// 执行通用确认弹窗选择（0 = 确认，1 = 取消）
// Execute the generic confirmation modal choice (0 = Confirm/Yes, 1 = Cancel/No)
void UiController::ExecuteConfirmModalChoice(int choice) {
    auto cm = m_model.confirmModal;
    m_model.confirmModal.active = false;
    if (choice != 0) return;

    if (cm.purpose == ConfirmModalPurpose::ButtonAction) {
        ModRegistry::Instance().InteractWithItem(cm.mod_index, cm.tab_index, cm.sec_index, cm.item_index, 0);
        AutoSaveActiveMod();
    } else if (cm.purpose == ConfirmModalPurpose::FileOverwrite) {
        CommitFileBrowserPath(cm.pendingFilePath);
    }
}

// 打开游戏设置风格文件浏览 / 文件夹选择 / 文件保存模态框
// Open the game-settings-styled file browser / folder picker / save dialog modal
void UiController::OpenFileBrowserForRow(const DisplayRow& row) {
    auto& fb = m_model.fileBrowser;
    fb.active = true;
    fb.mode = row.item.file_dialog_mode;
    fb.confirmOverwrite = (row.item.confirm_overwrite != 0);
    fb.title_utf8 = row.title_utf8;
    fb.filter_utf8 = row.item.file_filter;
    fb.targetModIndex = row.mod_index;
    fb.targetTabIndex = row.tab_index;
    fb.targetSecIndex = row.sec_index;
    fb.targetItemIndex = row.item_index;
    fb.editingFileName = false;
    fb.selectedEntry = 0;
    fb.scrollOffset = 0.0f;
    fb.targetScrollOffset = 0.0f;
    fb.isDraggingScrollbar = false;
    fb.fileNameBuffer.clear();

    fb.drives.clear();
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) != 0u) {
            std::string drv(1, static_cast<char>('A' + i));
            drv += ":";
            fb.drives.push_back(std::move(drv));
        }
    }

    std::error_code ec;
    std::filesystem::path startDir;
    if (!row.item.current_value.str_val.empty()) {
        std::filesystem::path curP(Utf8ToWide(row.item.current_value.str_val));
        if (std::filesystem::is_directory(curP, ec)) {
            startDir = curP;
        } else if (curP.has_parent_path() && std::filesystem::is_directory(curP.parent_path(), ec)) {
            startDir = curP.parent_path();
            fb.fileNameBuffer = WideToUtf8(curP.filename().c_str());
        }
    }
    if (startDir.empty() && !row.item.initial_directory.empty()) {
        std::filesystem::path initP(Utf8ToWide(row.item.initial_directory));
        if (std::filesystem::is_directory(initP, ec)) {
            startDir = initP;
        }
    }
    if (startDir.empty()) {
        startDir = std::filesystem::current_path(ec);
    }
    fb.currentDir = WideToUtf8(startDir.c_str());
    fb.currentDriveIndex = 0;
    if (!fb.currentDir.empty()) {
        const char drvChar = static_cast<char>(std::toupper(static_cast<unsigned char>(fb.currentDir[0])));
        for (std::size_t i = 0; i < fb.drives.size(); ++i) {
            if (!fb.drives[i].empty() && static_cast<char>(std::toupper(static_cast<unsigned char>(fb.drives[i][0]))) == drvChar) {
                fb.currentDriveIndex = i;
                break;
            }
        }
    }
    RefreshFileBrowserEntries();
}

// 刷新文件浏览器当前目录的子目录与符合扩展名过滤的文件条目
// Refresh subdirectories and extension-filtered files for the file browser's current directory
void UiController::RefreshFileBrowserEntries() {
    auto& fb = m_model.fileBrowser;
    fb.entries.clear();
    fb.selectedEntry = 0;
    fb.scrollOffset = 0.0f;
    fb.targetScrollOffset = 0.0f;
    fb.isDraggingScrollbar = false;

    std::vector<std::string> exts;
    if (!fb.filter_utf8.empty()) {
        std::size_t pos = 0;
        while (pos < fb.filter_utf8.size()) {
            const std::size_t sep = fb.filter_utf8.find(';', pos);
            std::string tok = fb.filter_utf8.substr(pos, sep == std::string::npos ? std::string::npos : sep - pos);
            for (char& c : tok) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            if (!tok.empty() && tok != "*" && tok != "*.*") {
                if (tok[0] == '*') tok.erase(0, 1);
                exts.push_back(std::move(tok));
            }
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
    }

    std::error_code ec;
    const std::filesystem::path dirPath(Utf8ToWide(fb.currentDir));
    std::vector<FileBrowserEntry> dirs;
    std::vector<FileBrowserEntry> files;

    if (std::filesystem::exists(dirPath, ec) && std::filesystem::is_directory(dirPath, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dirPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (ec) { ec.clear(); continue; }
            std::error_code typeEc;
            const bool isDir = entry.is_directory(typeEc);
            if (typeEc) continue;
            FileBrowserEntry item{};
            item.name_utf8 = WideToUtf8(entry.path().filename().c_str());
            item.full_path_utf8 = WideToUtf8(entry.path().c_str());
            item.is_dir = isDir;
            if (isDir) {
                dirs.push_back(std::move(item));
            } else if (fb.mode != CRIMSON_FILE_SELECT_FOLDER) {
                if (!exts.empty()) {
                    std::string ext = WideToUtf8(entry.path().extension().c_str());
                    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    if (std::find(exts.begin(), exts.end(), ext) == exts.end()) continue;
                }
                files.push_back(std::move(item));
            }
            if (dirs.size() + files.size() >= 512u) break;
        }
    }

    auto cmpName = [](const FileBrowserEntry& a, const FileBrowserEntry& b) {
        return a.name_utf8 < b.name_utf8;
    };
    std::sort(dirs.begin(), dirs.end(), cmpName);
    std::sort(files.begin(), files.end(), cmpName);
    fb.entries.reserve(dirs.size() + files.size());
    for (auto& d : dirs) fb.entries.push_back(std::move(d));
    for (auto& f : files) fb.entries.push_back(std::move(f));
}

// 执行文件浏览器确认操作：保存模式下若目标文件已存在且启用覆盖确认，则弹出覆盖确认框
// Execute file browser confirmation: in save mode, if target exists and overwrite confirmation is enabled, open confirm modal
void UiController::CommitFileBrowserSelection() {
    auto& fb = m_model.fileBrowser;
    if (!fb.active) return;

    if (fb.mode == CRIMSON_FILE_SELECT_FOLDER) {
        CommitFileBrowserPath(fb.currentDir);
        return;
    }

    std::string targetPath;
    if (!fb.fileNameBuffer.empty()) {
        std::filesystem::path p = std::filesystem::path(Utf8ToWide(fb.currentDir)) / std::filesystem::path(Utf8ToWide(fb.fileNameBuffer));
        targetPath = WideToUtf8(p.c_str());
    } else if (fb.selectedEntry < fb.entries.size() && !fb.entries[fb.selectedEntry].is_dir) {
        targetPath = fb.entries[fb.selectedEntry].full_path_utf8;
    }
    if (targetPath.empty()) return;

    if (fb.mode == CRIMSON_FILE_SAVE && fb.confirmOverwrite) {
        std::error_code ec;
        if (std::filesystem::exists(std::filesystem::path(Utf8ToWide(targetPath)), ec)) {
            auto& cm = m_model.confirmModal;
            cm.active = true;
            cm.purpose = ConfirmModalPurpose::FileOverwrite;
            cm.title_utf8 = I18nManager::Instance().GetText("cmm_file_overwrite_title", "Overwrite File?");
            cm.message_utf8 = targetPath + "\n\n" +
                              I18nManager::Instance().GetText("cmm_file_overwrite_msg", "This file already exists. Overwrite it?");
            cm.yes_text_utf8 = I18nManager::Instance().GetText("cmm_file_overwrite_yes", "Overwrite");
            cm.no_text_utf8 = I18nManager::Instance().GetText("cmm_key_cancel", "Cancel");
            cm.selectedButton = 1;
            cm.pendingFilePath = targetPath;
            return;
        }
    }

    CommitFileBrowserPath(targetPath);
}

// 最终将文件路径写入设置项并关闭文件浏览器
// Commit the final file path to the target setting item and close the file browser
void UiController::CommitFileBrowserPath(const std::string& fullPath) {
    auto& fb = m_model.fileBrowser;
    ModRegistry::Instance().SetItemTextValue(
        fb.targetModIndex, fb.targetTabIndex, fb.targetSecIndex, fb.targetItemIndex, fullPath);
    AutoSaveActiveMod();
    fb.active = false;
    fb.editingFileName = false;
}

// 用 DirectWrite HitTestPoint 将鼠标坐标精准转换为 UTF-8 字节偏移（支持单行与多行点击定位和拖拽选区）
// Convert mouse coordinates to a UTF-8 byte offset via DirectWrite HitTestPoint (for single- and multi-line click/drag selection)
std::size_t UiController::HitTestTextByteOffset(const std::string& utf8, const D2D1_RECT_F& textRect,
                                                float mouseX, float mouseY, float scrollY, bool multiline) const {
    if (utf8.empty()) return 0;
    IDWriteTextFormat* fmt = multiline ? m_theme.FormatEditMultiline() : m_theme.FormatValueLeft();
    if (!m_theme.DWriteFactory() || !fmt) return utf8.size();

    const std::wstring w = Utf8ToWide(utf8);
    const float layoutW = std::max(10.0f, textRect.right - textRect.left);
    const float layoutH = multiline ? 20000.0f : std::max(16.0f, textRect.bottom - textRect.top);
    IDWriteTextLayout* layout = nullptr;
    if (FAILED(m_theme.DWriteFactory()->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), fmt, layoutW, layoutH, &layout)) || !layout) {
        return utf8.size();
    }

    BOOL isTrailingHit = FALSE;
    BOOL isInside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics{};
    const float localX = std::max(0.0f, mouseX - textRect.left);
    const float localY = std::max(0.0f, (mouseY - textRect.top) + scrollY);
    UINT32 wPos = static_cast<UINT32>(w.size());
    if (SUCCEEDED(layout->HitTestPoint(localX, localY, &isTrailingHit, &isInside, &metrics))) {
        wPos = metrics.textPosition + (isTrailingHit ? metrics.length : 0u);
        if (wPos > w.size()) wPos = static_cast<UINT32>(w.size());
    }
    layout->Release();

    if (wPos == 0) return 0;
    const std::string prefix = WideToUtf8(w.substr(0, wPos).c_str());
    return std::min(prefix.size(), utf8.size());
}

// 打开居中弹窗式设置搜索
// Open the centered spotlight-style settings search modal
void UiController::OpenSearchModal() {
    m_model.search.active = true;
    m_model.search.editing = true;
    m_model.search.query.clear();
    m_model.search.selectedResult = 0;
    m_model.search.scrollOffset = 0.0f;
    m_model.isEditingText = true;
    m_model.editingMultiline = false;
    m_model.editingNumeric = false;
    m_model.editingIsHexColor = false;
    m_model.editingRowIndex = SIZE_MAX;
    m_model.editingBuffer.clear();
    m_model.editingCaret = 0;
    m_model.editingSelAnchor = 0;
    m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                     HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
    OverlayInput::Instance().SetTextEditing(true, false);
}

// 跳转到搜索弹窗中选中的结果（模组或指定页签的设置项）并关闭搜索弹窗
// Jump to the selected result in the search modal (mod or tab/item) and close the modal
void UiController::JumpToSearchResult(std::size_t resultIndex) {
    if (resultIndex < m_model.search.results.size()) {
        const auto res = m_model.search.results[resultIndex];
        if (!m_model.inDetail) {
            m_model.savedListIndex = resultIndex;
            m_model.activeModId = res.mod_id;
            m_model.activeModIndex = res.mod_index;
            m_model.activeTabIndex = 0;
            m_model.selectedRowIndex = 0;
            m_model.scrollOffset = 0.0f;
            m_model.targetScrollOffset = 0.0f;
            m_model.inDetail = true;
        } else {
            m_model.activeTabIndex = res.tab_index;
            m_model.search.active = false;
            m_model.search.editing = false;
            m_model.search.query.clear();
            m_model.Rebuild(I18nManager::Instance().GetActiveLanguage());
            for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
                if (m_model.rows[i].item.key == res.item_key) {
                    m_model.selectedRowIndex = i;
                    m_model.ScrollFocusIntoView();
                    break;
                }
            }
        }
    }
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.search.query.clear();
    CancelTextEdit();
}

// 统一处理关闭菜单请求（详情页存在未保存修改且未开启自动保存时弹出询问弹窗）；返回 false 表示立即关闭菜单
// Unified menu-close request handler (opens save prompt when in details with unsaved changes and auto-save off); returns false to close immediately
bool UiController::RequestCloseMenu() {
    if (m_model.inDetail && !HostConfigStore::Instance().GetSnapshot().auto_save &&
        ModRegistry::Instance().HasUnsavedChanges(m_model.activeModIndex)) {
        m_model.savePrompt.active = true;
        m_model.savePrompt.exitTarget = SavePromptExitTarget::CloseMenu;
        m_model.savePrompt.selectedButton = 0;
        return true;
    }
    return false;
}

// 提交当前文本编辑：按编辑类型（十六进制颜色 / 数值 / 普通文本）把缓冲区写回模组设置
// Commit the active text edit: write the buffer back to the mod setting as hex color, number, or plain text depending on the edit mode
void UiController::CommitTextEdit() {
    if (!m_model.isEditingText) return;
    if (m_model.search.editing) {
        // 搜索弹窗确认：跳转到当前高亮的搜索结果并关闭弹窗
        // Search modal confirm: jump to the highlighted search result and close the modal
        JumpToSearchResult(m_model.search.selectedResult);
        return;
    }
    if (m_model.fileBrowser.active && m_model.fileBrowser.editingFileName) {
        // 文件浏览器文件名输入确认：写回文件名缓冲并退出文本编辑态
        // File browser filename confirm: copy buffer back to fileNameBuffer and leave text editing
        m_model.fileBrowser.fileNameBuffer = m_model.editingBuffer;
        m_model.fileBrowser.editingFileName = false;
        CancelTextEdit();
        return;
    }
    if (m_model.editingRowIndex < m_model.rows.size()) {
        const auto& row = m_model.rows[m_model.editingRowIndex];
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        if (m_model.editingIsHexColor) {
            // 十六进制颜色编辑：解析成功才应用
            // Hex color edit: apply only when parsing succeeds
            CrimsonColorRGBA col{};
            if (ParseHexColor(m_model.editingBuffer, col)) {
                OwnedSettingValue val;
                val.type = CRIMSON_VALUE_COLOR;
                val.color_val = col;
                ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            }
        } else if (m_model.editingNumeric) {
            // 数值编辑：夹取到取值范围，整数项四舍五入取整
            // Numeric edit: clamp to the allowed range, round for integer items
            try {
                float v = std::stof(m_model.editingBuffer);
                v = std::clamp(v, row.item.min_value, row.item.max_value);
                OwnedSettingValue val;
                if (row.item.is_integer || row.item.current_value.type == CRIMSON_VALUE_INT) {
                    // 整数设置项使用 INT 类型存储
                    // Store integer settings as CRIMSON_VALUE_INT
                    val.type = CRIMSON_VALUE_INT;
                    val.int_val = static_cast<std::int32_t>(std::lround(v));
                } else {
                    val.type = CRIMSON_VALUE_FLOAT;
                    val.float_val = v;
                }
                ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            } catch (...) {
            }
        } else {
            ModRegistry::Instance().SetItemTextValue(
                row.mod_index, row.tab_index, row.sec_index, row.item_index, m_model.editingBuffer);
        }
        AutoSaveActiveMod();
    }
    CancelTextEdit();
}

// 取消文本编辑：清空全部编辑状态（缓冲区、光标、选区、IME）并通知输入层
// Cancel text editing: clear all edit state (buffer, caret, selection, IME) and notify the input layer
void UiController::CancelTextEdit() {
    const bool wasSearch = m_model.search.editing;
    m_model.isEditingText = false;
    m_model.editingMultiline = false;
    m_model.editingNumeric = false;
    m_model.editingIsHexColor = false;
    m_model.editingRowIndex = SIZE_MAX;
    m_model.editingBuffer.clear();
    m_model.editingCaret = 0;
    m_model.editingSelAnchor = 0;
    m_model.imeComposition.clear();
    m_model.imeCursorPos = -1;
    m_model.imeActive = false;
    m_model.imeCandidates = {};
    m_model.multilineModal.active = false;
    m_model.fileBrowser.editingFileName = false;
    m_model.search.active = false;
    m_model.search.editing = false;
    m_model.isDraggingTextSel = false;
    if (wasSearch) {
        m_model.search.query.clear();
        m_model.search.results.clear();
    }
    m_model.virtualKeyboard.active = false;
    m_model.virtualKeyboard.shiftOn = false;
    m_model.virtualKeyboard.selectedRow = 0;
    m_model.virtualKeyboard.selectedCol = 0;
    m_model.virtualKeyboard.keys.clear();
    OverlayInput::Instance().SetTextEditing(false, false);
}

// 删除当前选区文本（光标与选区锚点之间的部分），并把光标收拢到删除起点
// Delete the selected text between caret and selection anchor, then collapse the caret to the deletion start
void UiController::DeleteSelectedText() {
    const std::size_t a = std::min(m_model.editingSelAnchor, m_model.editingBuffer.size());
    const std::size_t b = std::min(m_model.editingCaret, m_model.editingBuffer.size());
    if (a == b) return;
    const std::size_t lo = std::min(a, b);
    const std::size_t hi = std::max(a, b);
    m_model.editingBuffer.erase(lo, hi - lo);
    m_model.editingCaret = lo;
    m_model.editingSelAnchor = lo;
}

// 在光标处插入 UTF-8 文本（先删除选区），超过长度上限则拒绝插入
// Insert UTF-8 text at the caret (deleting any selection first); reject when it would exceed maxLen
void UiController::InsertTextAtCaret(const std::string& utf8, std::size_t maxLen) {
    if (utf8.empty()) return;
    DeleteSelectedText();
    if (m_model.editingBuffer.size() + utf8.size() > maxLen) return;
    m_model.editingCaret = std::min(m_model.editingCaret, m_model.editingBuffer.size());
    m_model.editingBuffer.insert(m_model.editingCaret, utf8);
    m_model.editingCaret += utf8.size();
    m_model.editingSelAnchor = m_model.editingCaret;
}

// 多行编辑中上下移动光标：按字节列对齐到目标行，并回退到 UTF-8 字符边界
// Move the caret up/down one line in multiline editing: align to the same byte column on the target line and backtrack to a UTF-8 character boundary
void UiController::MoveCaretVertical(int lineDelta, bool extendSelection) {
    const auto& buf = m_model.editingBuffer;
    const std::size_t pos = std::min(m_model.editingCaret, buf.size());

    std::size_t curLineStart = buf.rfind('\n', pos == 0 ? 0 : pos - 1);
    if (pos == 0 || curLineStart == std::string::npos) curLineStart = 0;
    else ++curLineStart;
    const std::size_t colBytes = pos - curLineStart;

    if (lineDelta < 0) {
        if (curLineStart == 0) {
            m_model.editingCaret = 0;
        } else {
            const std::size_t prevLineEnd = curLineStart - 1;
            std::size_t prevLineStart = (prevLineEnd == 0) ? std::string::npos : buf.rfind('\n', prevLineEnd - 1);
            prevLineStart = (prevLineStart == std::string::npos) ? 0 : (prevLineStart + 1);
            m_model.editingCaret = std::min(prevLineStart + colBytes, prevLineEnd);
            // 0xC0 掩码识别 UTF-8 后续字节（10xxxxxx），回退到字符起始字节
            // Mask 0xC0 detects UTF-8 continuation bytes (10xxxxxx); backtrack to the character lead byte
            while (m_model.editingCaret > prevLineStart &&
                   (static_cast<unsigned char>(buf[m_model.editingCaret]) & 0xC0u) == 0x80u) {
                --m_model.editingCaret;
            }
        }
    } else if (lineDelta > 0) {
        const std::size_t curLineEnd = buf.find('\n', pos);
        if (curLineEnd == std::string::npos) {
            m_model.editingCaret = buf.size();
        } else {
            const std::size_t nextLineStart = curLineEnd + 1;
            std::size_t nextLineEnd = buf.find('\n', nextLineStart);
            if (nextLineEnd == std::string::npos) nextLineEnd = buf.size();
            m_model.editingCaret = std::min(nextLineStart + colBytes, nextLineEnd);
            // 同上：目标行内回退到 UTF-8 字符边界
            // Same as above: backtrack to a UTF-8 character boundary on the target line
            while (m_model.editingCaret > nextLineStart && m_model.editingCaret < buf.size() &&
                   (static_cast<unsigned char>(buf[m_model.editingCaret]) & 0xC0u) == 0x80u) {
                --m_model.editingCaret;
            }
        }
    }
    if (!extendSelection) m_model.editingSelAnchor = m_model.editingCaret;
}

// 构建手柄虚拟键盘按键网格与几何布局：根据数值 / Hex 颜色 / 普通文本模式自动切换紧凑布局
// Build the gamepad virtual keyboard key grid and geometry: auto-switches compact layout for numeric / hex color / plain text modes
void UiController::BuildVirtualKeyboardLayout(const ViewportMetrics& vp) {
    auto& vk = m_model.virtualKeyboard;
    vk.keys.clear();
    if (!vk.active || !m_model.isEditingText) {
        vk.panelBounds = {0, 0, 0, 0};
        vk.previewBounds = {0, 0, 0, 0};
        vk.rowCount = 0;
        return;
    }

    const std::wstring lblShift   = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_shift", "Shift"));
    const std::wstring lblSpace   = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_space", "Space"));
    const std::wstring lblBksp    = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_backspace", "Backspace"));
    const std::wstring lblClear   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_clear", "Clear"));
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));
    const std::wstring lblConfirm = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm"));
    const std::wstring lblCancel  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"));

    auto addCharRow = [&](int rowIdx, const char* const* chars, int count) {
        for (int c = 0; c < count; ++c) {
            VirtualKeyCell cell{};
            cell.kind = VirtualKeyKind::Char;
            cell.insertText = chars[c];
            cell.label = Utf8ToWide(cell.insertText);
            cell.row = rowIdx;
            cell.col = c;
            cell.colSpan = 1;
            vk.keys.push_back(std::move(cell));
        }
    };
    auto addActionKey = [&](int rowIdx, int colIdx, int span, VirtualKeyKind kind, const std::wstring& label) {
        VirtualKeyCell cell{};
        cell.kind = kind;
        cell.label = label;
        cell.row = rowIdx;
        cell.col = colIdx;
        cell.colSpan = span;
        vk.keys.push_back(std::move(cell));
    };

    int cols = 10;
    int rows = 5;
    if (m_model.editingNumeric) {
        // 数值模式：4x4 精简小键盘
        // Numeric mode: compact 4x4 numpad
        cols = 4;
        rows = 4;
        static constexpr const char* kR0[] = { "7", "8", "9" };
        static constexpr const char* kR1[] = { "4", "5", "6", "-" };
        static constexpr const char* kR2[] = { "1", "2", "3", "." };
        addCharRow(0, kR0, 3);
        addActionKey(0, 3, 1, VirtualKeyKind::Backspace, lblBksp);
        addCharRow(1, kR1, 4);
        addCharRow(2, kR2, 4);
        static constexpr const char* kZero[] = { "0" };
        addCharRow(3, kZero, 1);
        addActionKey(3, 1, 1, VirtualKeyKind::Clear, lblClear);
        addActionKey(3, 2, 1, VirtualKeyKind::Cancel, lblCancel);
        addActionKey(3, 3, 1, VirtualKeyKind::Confirm, lblConfirm);
    } else if (m_model.editingIsHexColor) {
        // Hex 颜色模式：5x4 十六进制小键盘
        // Hex color mode: compact 5x4 hex keypad
        cols = 5;
        rows = 4;
        static constexpr const char* kR0[] = { "0", "1", "2", "3", "A" };
        static constexpr const char* kR1[] = { "4", "5", "6", "7", "B" };
        static constexpr const char* kR2[] = { "8", "9", "C", "D", "E" };
        static constexpr const char* kR3[] = { "F", "#" };
        addCharRow(0, kR0, 5);
        addCharRow(1, kR1, 5);
        addCharRow(2, kR2, 5);
        addCharRow(3, kR3, 2);
        addActionKey(3, 2, 1, VirtualKeyKind::Backspace, lblBksp);
        addActionKey(3, 3, 1, VirtualKeyKind::Clear, lblClear);
        addActionKey(3, 4, 1, VirtualKeyKind::Confirm, lblConfirm);
    } else {
        // 标准 QWERTY 文本模式：10x5 紧凑键盘（支持 Shift 切换大小写与符号）
        // Standard QWERTY text mode: compact 10x5 keyboard (Shift toggles case and punctuation)
        cols = 10;
        rows = 5;
        static constexpr const char* kDigits[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "0" };
        static constexpr const char* kLow1[]   = { "q", "w", "e", "r", "t", "y", "u", "i", "o", "p" };
        static constexpr const char* kUp1[]    = { "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P" };
        static constexpr const char* kLow2[]   = { "a", "s", "d", "f", "g", "h", "j", "k", "l", "-" };
        static constexpr const char* kUp2[]    = { "A", "S", "D", "F", "G", "H", "J", "K", "L", "_" };
        static constexpr const char* kLow3[]   = { "z", "x", "c", "v", "b", "n", "m", ".", ",", "/" };
        static constexpr const char* kUp3[]    = { "Z", "X", "C", "V", "B", "N", "M", ":", ";", "?" };
        addCharRow(0, kDigits, 10);
        addCharRow(1, vk.shiftOn ? kUp1 : kLow1, 10);
        addCharRow(2, vk.shiftOn ? kUp2 : kLow2, 10);
        addCharRow(3, vk.shiftOn ? kUp3 : kLow3, 10);
        addActionKey(4, 0, 2, VirtualKeyKind::Shift, lblShift);
        addActionKey(4, 2, 3, VirtualKeyKind::Space, lblSpace);
        addActionKey(4, 5, 2, VirtualKeyKind::Backspace, lblBksp);
        addActionKey(4, 7, 1, m_model.editingMultiline ? VirtualKeyKind::Newline : VirtualKeyKind::Clear,
                     m_model.editingMultiline ? lblNewline : lblClear);
        addActionKey(4, 8, 2, VirtualKeyKind::Confirm, lblConfirm);
    }

    vk.rowCount = rows;
    vk.selectedRow = std::clamp(vk.selectedRow, 0, std::max(0, rows - 1));
    // 统计选中行的按键数并夹紧 selectedCol
    // Count keys on the selected row and clamp selectedCol
    int rowKeyCount = 0;
    for (const auto& k : vk.keys) {
        if (k.row == vk.selectedRow) ++rowKeyCount;
    }
    vk.selectedCol = std::clamp(vk.selectedCol, 0, std::max(0, rowKeyCount - 1));

    // 计算居中贴底面板与每个按键单元格矩形
    // Compute centered bottom-anchored panel and per-key cell rects
    const float keyW = (cols <= 5) ? 104.0f : 74.0f;
    const float keyH = 48.0f;
    const float gap = 8.0f;
    const float padX = 24.0f;
    const float padTop = 74.0f;
    const float padBot = 20.0f;
    const float gridW = static_cast<float>(cols) * keyW + static_cast<float>(cols - 1) * gap;
    const float gridH = static_cast<float>(rows) * keyH + static_cast<float>(rows - 1) * gap;
    const float panelW = gridW + padX * 2.0f;
    const float panelH = padTop + gridH + padBot;
    const float panelLeft = std::floor((vp.viewW - panelW) * 0.5f);
    const float panelBottom = std::floor(vp.KeyguideY() - 18.0f);
    const float panelTop = panelBottom - panelH;
    vk.panelBounds = D2D1::RectF(panelLeft, panelTop, panelLeft + panelW, panelBottom);
    vk.previewBounds = D2D1::RectF(panelLeft + padX, panelTop + 16.0f, panelLeft + panelW - padX, panelTop + 58.0f);

    const float gridLeft = panelLeft + padX;
    const float gridTop = panelTop + padTop;
    for (auto& k : vk.keys) {
        const float x0 = gridLeft + static_cast<float>(k.col) * (keyW + gap);
        const float w = static_cast<float>(k.colSpan) * keyW + static_cast<float>(k.colSpan - 1) * gap;
        const float y0 = gridTop + static_cast<float>(k.row) * (keyH + gap);
        k.bounds = D2D1::RectF(x0, y0, x0 + w, y0 + keyH);
    }
}

// 激活虚拟键盘中的单个按键：输入字符或执行 Shift / 空格 / 退格 / 换行 / 清空 / 确认 / 取消
// Activate a single key on the virtual keyboard: insert char or execute Shift / Space / Backspace / Newline / Clear / Confirm / Cancel
void UiController::ActivateVirtualKey(const VirtualKeyCell& cell, std::size_t maxLen) {
    switch (cell.kind) {
        case VirtualKeyKind::Char:
            InsertTextAtCaret(cell.insertText, maxLen);
            break;
        case VirtualKeyKind::Shift:
            m_model.virtualKeyboard.shiftOn = !m_model.virtualKeyboard.shiftOn;
            break;
        case VirtualKeyKind::Space:
            InsertTextAtCaret(" ", maxLen);
            break;
        case VirtualKeyKind::Backspace:
            if (m_model.editingCaret != m_model.editingSelAnchor) {
                DeleteSelectedText();
            } else if (m_model.editingCaret > 0) {
                const std::size_t prev = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                m_model.editingBuffer.erase(prev, m_model.editingCaret - prev);
                m_model.editingCaret = prev;
                m_model.editingSelAnchor = prev;
            }
            break;
        case VirtualKeyKind::Clear:
            m_model.editingBuffer.clear();
            m_model.editingCaret = 0;
            m_model.editingSelAnchor = 0;
            break;
        case VirtualKeyKind::Newline:
            if (!m_model.editingIsHexColor && !m_model.editingNumeric) {
                m_model.editingMultiline = true;
                InsertTextAtCaret("\n", std::max<std::size_t>(maxLen, 512u));
            }
            break;
        case VirtualKeyKind::Confirm:
            CommitTextEdit();
            break;
        case VirtualKeyKind::Cancel:
            CancelTextEdit();
            break;
    }
}

// 构建可点击的虚拟手柄测试面板几何布局（锚定在右下角按键提示栏上方）
// Build the clickable virtual gamepad test panel layout (anchored above the bottom-right keyguide bar)
void UiController::BuildVirtualGamepadLayout(const ViewportMetrics& vp) {
    auto& gp = m_model.virtualGamepad;
    gp.buttons.clear();
    gp.active = HostConfigStore::Instance().GetSnapshot().virtual_gamepad_overlay;
    if (!gp.active) {
        gp.panelBounds = {0, 0, 0, 0};
        return;
    }

    const float panelW = 316.0f;
    const float panelH = 224.0f;
    const float right = vp.viewW - 44.0f;
    const float bottom = vp.KeyguideY() - 18.0f;
    const float left = right - panelW;
    const float top = bottom - panelH;
    gp.panelBounds = D2D1::RectF(left, top, right, bottom);

    auto addBtn = [&](VirtualPadButtonId id, unsigned bit, float x, float y, float w, float h) {
        gp.buttons.push_back({ id, bit, D2D1::RectF(x, y, x + w, y + h) });
    };

    // 顶部肩键与 Start：LT / Start / RT
    // Top triggers and Start: LT / Start / RT
    addBtn(VirtualPadButtonId::LT,    16, left + 16.0f,  top + 14.0f, 64.0f, 38.0f);
    addBtn(VirtualPadButtonId::Start,  4, left + 126.0f, top + 14.0f, 64.0f, 38.0f);
    addBtn(VirtualPadButtonId::RT,    17, right - 80.0f, top + 14.0f, 64.0f, 38.0f);

    // 左半十字键（↑ ↓ ← →）
    // Left D-pad (Up / Down / Left / Right)
    const float dCx = left + 74.0f;
    const float dCy = top + 136.0f;
    constexpr float kBtnS = 44.0f;
    addBtn(VirtualPadButtonId::Up,    0, dCx - kBtnS * 0.5f, dCy - kBtnS * 1.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::Down,  1, dCx - kBtnS * 0.5f, dCy + kBtnS * 0.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::Left,  2, dCx - kBtnS * 1.5f, dCy - kBtnS * 0.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::Right, 3, dCx + kBtnS * 0.5f, dCy - kBtnS * 0.5f, kBtnS, kBtnS);

    // 右半功能键（Y 上 / X 左 / B 右 / A 下）
    // Right face buttons (Y top / X left / B right / A bottom)
    const float fCx = right - 74.0f;
    const float fCy = top + 136.0f;
    addBtn(VirtualPadButtonId::Y, 15, fCx - kBtnS * 0.5f, fCy - kBtnS * 1.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::A, 12, fCx - kBtnS * 0.5f, fCy + kBtnS * 0.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::X, 14, fCx - kBtnS * 1.5f, fCy - kBtnS * 0.5f, kBtnS, kBtnS);
    addBtn(VirtualPadButtonId::B, 13, fCx + kBtnS * 0.5f, fCy - kBtnS * 0.5f, kBtnS, kBtnS);
}

// 处理虚拟手柄测试面板的鼠标点击：把点击翻译为与真实手柄一致的动作或编辑操作；返回 true 表示点击已被消费
// Handle mouse clicks on the virtual gamepad test panel: translate clicks into exact gamepad actions/edits; returns true when consumed
bool UiController::HandleVirtualGamepadClick(const MouseState& mouse, std::vector<OverlayAction>& actions) {
    const auto& gp = m_model.virtualGamepad;
    if (!gp.active || !mouse.valid || !PointInRect(mouse.x, mouse.y, gp.panelBounds)) {
        return false;
    }
    if (!mouse.leftClicked) {
        return false;
    }
    for (const auto& btn : gp.buttons) {
        if (!PointInRect(mouse.x, mouse.y, btn.bounds)) continue;
        if (m_model.isEditingText) {
            switch (btn.id) {
                case VirtualPadButtonId::Up:    actions.push_back(OverlayAction::NavUp); break;
                case VirtualPadButtonId::Down:  actions.push_back(OverlayAction::NavDown); break;
                case VirtualPadButtonId::Left:  actions.push_back(OverlayAction::NavLeft); break;
                case VirtualPadButtonId::Right: actions.push_back(OverlayAction::NavRight); break;
                case VirtualPadButtonId::A:     actions.push_back(OverlayAction::Activate); break;
                case VirtualPadButtonId::B:     actions.push_back(OverlayAction::BackOrClose); break;
                case VirtualPadButtonId::Y:     actions.push_back(OverlayAction::ResetDefault); break;
                case VirtualPadButtonId::Start: actions.push_back(OverlayAction::SaveSettings); break;
                case VirtualPadButtonId::X:
                    if (m_model.editingCaret != m_model.editingSelAnchor) {
                        DeleteSelectedText();
                    } else if (m_model.editingCaret > 0) {
                        const std::size_t prev = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                        m_model.editingBuffer.erase(prev, m_model.editingCaret - prev);
                        m_model.editingCaret = prev;
                        m_model.editingSelAnchor = prev;
                    }
                    break;
                case VirtualPadButtonId::LT:
                    m_model.editingCaret = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingSelAnchor = m_model.editingCaret;
                    break;
                case VirtualPadButtonId::RT:
                    m_model.editingCaret = NextUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingSelAnchor = m_model.editingCaret;
                    break;
            }
        } else {
            switch (btn.id) {
                case VirtualPadButtonId::Up:    actions.push_back(OverlayAction::NavUp); break;
                case VirtualPadButtonId::Down:  actions.push_back(OverlayAction::NavDown); break;
                case VirtualPadButtonId::Left:  actions.push_back(OverlayAction::NavLeft); break;
                case VirtualPadButtonId::Right: actions.push_back(OverlayAction::NavRight); break;
                case VirtualPadButtonId::A:
                case VirtualPadButtonId::X:     actions.push_back(OverlayAction::Activate); break;
                case VirtualPadButtonId::B:     actions.push_back(OverlayAction::BackOrClose); break;
                case VirtualPadButtonId::Y:     actions.push_back(OverlayAction::ResetDefault); break;
                case VirtualPadButtonId::LT:    actions.push_back(OverlayAction::PrevTab); break;
                case VirtualPadButtonId::RT:    actions.push_back(OverlayAction::NextTab); break;
                case VirtualPadButtonId::Start: actions.push_back(OverlayAction::SaveSettings); break;
            }
        }
        return true;
    }
    return true;
}

// 处理文本编辑状态下的输入：同时兼容手柄虚拟键盘、物理键盘与鼠标交互
// Handle input while text editing: supports gamepad virtual keyboard, physical keyboard and mouse interaction together
void UiController::ProcessTextEditInput(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions, const MouseState& mouse) {
    // 编辑长度上限：优先取设置项自身的 max_length，否则多行 1024、单行 128
    // Edit length cap: prefer the item's own max_length, else 1024 for multiline, 128 for single-line
    const std::size_t maxLen = (m_model.editingRowIndex < m_model.rows.size() &&
                                m_model.rows[m_model.editingRowIndex].item.max_length > 0)
                                   ? m_model.rows[m_model.editingRowIndex].item.max_length
                                   : (m_model.editingMultiline ? 1024u : 128u);

    // 手柄驱动虚拟键盘（若在编辑态下收到手柄方向键/A键且虚拟键盘未打开，自动唤出）
    // Gamepad drives the virtual keyboard (auto-opens if a gamepad nav/activate action arrives while editing)
    for (OverlayAction act : actions) {
        if (!m_model.virtualKeyboard.active &&
            (act == OverlayAction::NavUp || act == OverlayAction::NavDown ||
             act == OverlayAction::NavLeft || act == OverlayAction::NavRight ||
             act == OverlayAction::Activate)) {
            m_model.virtualKeyboard.active = true;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = 0;
            continue;
        }
        if (act == OverlayAction::BackOrClose || act == OverlayAction::ToggleOpen) {
            CancelTextEdit();
            return;
        }
        if (act == OverlayAction::SaveSettings) {
            CommitTextEdit();
            return;
        }
        if (!m_model.virtualKeyboard.active) continue;

        auto& vk = m_model.virtualKeyboard;
        auto countColsInRow = [&](int r) -> int {
            int cnt = 0;
            for (const auto& k : vk.keys) if (k.row == r) ++cnt;
            return cnt;
        };
        switch (act) {
            case OverlayAction::NavUp:
                if (vk.rowCount > 0) {
                    vk.selectedRow = (vk.selectedRow + vk.rowCount - 1) % vk.rowCount;
                    vk.selectedCol = std::clamp(vk.selectedCol, 0, std::max(0, countColsInRow(vk.selectedRow) - 1));
                }
                break;
            case OverlayAction::NavDown:
                if (vk.rowCount > 0) {
                    vk.selectedRow = (vk.selectedRow + 1) % vk.rowCount;
                    vk.selectedCol = std::clamp(vk.selectedCol, 0, std::max(0, countColsInRow(vk.selectedRow) - 1));
                }
                break;
            case OverlayAction::NavLeft: {
                const int cnt = countColsInRow(vk.selectedRow);
                if (cnt > 0) vk.selectedCol = (vk.selectedCol + cnt - 1) % cnt;
                break;
            }
            case OverlayAction::NavRight: {
                const int cnt = countColsInRow(vk.selectedRow);
                if (cnt > 0) vk.selectedCol = (vk.selectedCol + 1) % cnt;
                break;
            }
            case OverlayAction::ResetDefault:
                // 手柄 Y 键：文本模式切换大小写并立即刷新键面，数值/Hex 模式清空输入
                // Gamepad Y button: toggles Shift in text mode and refreshes keys immediately; clears input in numeric/hex mode
                if (!m_model.editingNumeric && !m_model.editingIsHexColor) {
                    vk.shiftOn = !vk.shiftOn;
                    BuildVirtualKeyboardLayout(vp);
                } else {
                    m_model.editingBuffer.clear();
                    m_model.editingCaret = 0;
                    m_model.editingSelAnchor = 0;
                }
                break;
            case OverlayAction::Activate: {
                int idxInRow = 0;
                for (const auto& k : vk.keys) {
                    if (k.row != vk.selectedRow) continue;
                    if (idxInRow == vk.selectedCol) {
                        const bool wasShift = (k.kind == VirtualKeyKind::Shift);
                        ActivateVirtualKey(k, maxLen);
                        if (!m_model.isEditingText) return;
                        if (wasShift) BuildVirtualKeyboardLayout(vp);
                        break;
                    }
                    ++idxInRow;
                }
                break;
            }
            default:
                break;
        }
    }

    if (mouse.rightClicked) {
        // 右键直接取消文本编辑
        // Right-click cancels text editing directly
        CancelTextEdit();
        return;
    }
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));
    if (mouse.leftClicked) {
        // 若虚拟键盘处于开启态，优先命中虚拟键盘按键
        // When the virtual keyboard is active, prioritize virtual keyboard key hits
        if (m_model.virtualKeyboard.active) {
            for (const auto& k : m_model.virtualKeyboard.keys) {
                if (PointInRect(mouse.x, mouse.y, k.bounds)) {
                    ActivateVirtualKey(k, maxLen);
                    return;
                }
            }
            if (PointInRect(mouse.x, mouse.y, m_model.virtualKeyboard.panelBounds)) {
                return;
            }
        }
        // 多行文本编辑模态框按钮与点击命中（支持鼠标精准定位光标与拖拽选区）
        // Multiline text editor modal button and area hit-testing (supports mouse click-to-caret and drag selection)
        if (m_model.multilineModal.active) {
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.confirmBtnBounds)) {
                CommitTextEdit();
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.cancelBtnBounds)) {
                CancelTextEdit();
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.editorBounds)) {
                const auto& eb = m_model.multilineModal.editorBounds;
                const D2D1_RECT_F tr = D2D1::RectF(eb.left + 14.0f, eb.top + 12.0f, eb.right - 18.0f, eb.bottom - 12.0f);
                const std::size_t off = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, m_model.multilineScrollY, true);
                m_model.editingCaret = off;
                m_model.editingSelAnchor = off;
                m_model.isDraggingTextSel = true;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.multilineModal.panelBounds)) {
                return;
            }
            CommitTextEdit();
            return;
        }
        // 搜索弹窗编辑时的点击处理（点击清空按钮、输入框或直接点击结果项跳转）
        // Click handling while the search modal is active (clear button, input box or clicking a result to jump)
        if (m_model.search.active) {
            if (!m_model.editingBuffer.empty() && PointInRect(mouse.x, mouse.y, m_model.search.clearBtnBounds)) {
                m_model.editingBuffer.clear();
                m_model.search.query.clear();
                m_model.editingCaret = 0;
                m_model.editingSelAnchor = 0;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.search.barBounds)) {
                const auto& sb = m_model.search.barBounds;
                const D2D1_RECT_F tr = D2D1::RectF(sb.left + 14.0f, sb.top + 2.0f, sb.right - 38.0f, sb.bottom - 2.0f);
                const std::size_t off = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
                m_model.editingCaret = off;
                m_model.editingSelAnchor = off;
                m_model.isDraggingTextSel = true;
                return;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.search.listBounds)) {
                for (std::size_t i = 0; i < m_model.search.results.size(); ++i) {
                    if (PointInRect(mouse.x, mouse.y, m_model.search.results[i].bounds)) {
                        JumpToSearchResult(i);
                        return;
                    }
                }
                return;
            }
            if (!PointInRect(mouse.x, mouse.y, m_model.search.panelBounds)) {
                CancelTextEdit();
                return;
            }
            return;
        }
        // 文件浏览器文件名输入框编辑时的点击处理
        // Click handling while editing the filename inside the file browser modal
        if (m_model.fileBrowser.active && m_model.fileBrowser.editingFileName) {
            if (PointInRect(mouse.x, mouse.y, m_model.fileBrowser.fileNameBounds)) {
                const auto& fn = m_model.fileBrowser.fileNameBounds;
                const D2D1_RECT_F tr = D2D1::RectF(fn.left + 12.0f, fn.top, fn.right - 12.0f, fn.bottom);
                const std::size_t off = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
                m_model.editingCaret = off;
                m_model.editingSelAnchor = off;
                m_model.isDraggingTextSel = true;
                return;
            }
            CommitTextEdit();
            return;
        }
        // 优先响应底部按键提示栏按钮点击（换行/保存/取消/确认）
        // Prioritize bottom keyguide button clicks (Newline/Save/Cancel/Confirm)
        for (const auto& kg : m_model.keyguides) {
            const bool hit = (mouse.x >= kg.bounds.left - 4.0f && mouse.x <= kg.bounds.right + 4.0f &&
                              mouse.y >= kg.bounds.top - 8.0f && mouse.y <= kg.bounds.bottom + 12.0f);
            if (hit) {
                if (kg.label == lblNewline) {
                    if (m_model.editingBuffer.size() < maxLen) {
                        m_model.editingBuffer.insert(m_model.editingCaret, "\n");
                        m_model.editingCaret += 1;
                        m_model.editingSelAnchor = m_model.editingCaret;
                    }
                    return;
                }
                if (kg.action == OverlayAction::BackOrClose) {
                    CancelTextEdit();
                    return;
                }
                if (kg.action == OverlayAction::Activate || kg.action == OverlayAction::SaveSettings) {
                    CommitTextEdit();
                    return;
                }
            }
        }
        if (m_model.editingRowIndex >= m_model.rows.size() ||
            !PointInRect(mouse.x, mouse.y, m_model.rows[m_model.editingRowIndex].controlBounds)) {
            CommitTextEdit();
            return;
        }
        // 点击单行输入框内部：使用 DirectWrite 精确命中测试定位光标并开启拖拽选区
        // Clicking inside a single-line input box: position caret via DirectWrite hit-test and start drag selection
        const auto& row = m_model.rows[m_model.editingRowIndex];
        const D2D1_RECT_F tr = D2D1::RectF(row.controlBounds.left + 20.0f, row.bounds.top + 4.0f,
                                           row.controlBounds.right - 24.0f, row.bounds.bottom - 4.0f);
        const std::size_t off = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
        m_model.editingCaret = off;
        m_model.editingSelAnchor = off;
        m_model.isDraggingTextSel = true;
    }

    if (mouse.leftReleased || !mouse.leftDown) {
        m_model.isDraggingTextSel = false;
    } else if (m_model.isDraggingTextSel && mouse.valid && mouse.moved) {
        // 鼠标左键拖拽选区：实时更新光标位置并保持锚点不变
        // Left-button drag selection: update caret live while keeping selection anchor fixed
        if (m_model.multilineModal.active) {
            const auto& eb = m_model.multilineModal.editorBounds;
            const D2D1_RECT_F tr = D2D1::RectF(eb.left + 14.0f, eb.top + 12.0f, eb.right - 18.0f, eb.bottom - 12.0f);
            m_model.editingCaret = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, m_model.multilineScrollY, true);
        } else if (m_model.search.editing) {
            const auto& sb = m_model.search.barBounds;
            const D2D1_RECT_F tr = D2D1::RectF(sb.left + 12.0f, sb.top, sb.right - 32.0f, sb.bottom);
            m_model.editingCaret = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
        } else if (m_model.fileBrowser.active && m_model.fileBrowser.editingFileName) {
            const auto& fn = m_model.fileBrowser.fileNameBounds;
            const D2D1_RECT_F tr = D2D1::RectF(fn.left + 12.0f, fn.top, fn.right - 12.0f, fn.bottom);
            m_model.editingCaret = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
        } else if (m_model.editingRowIndex < m_model.rows.size()) {
            const auto& row = m_model.rows[m_model.editingRowIndex];
            const D2D1_RECT_F tr = D2D1::RectF(row.controlBounds.left + 20.0f, row.bounds.top + 4.0f,
                                               row.controlBounds.right - 24.0f, row.bounds.bottom - 4.0f);
            m_model.editingCaret = HitTestTextByteOffset(m_model.editingBuffer, tr, mouse.x, mouse.y, 0.0f, false);
        }
    }

    if (m_model.multilineModal.active && std::fabs(mouse.wheelDelta) > 0.01f &&
        PointInRect(mouse.x, mouse.y, m_model.multilineModal.editorBounds)) {
        m_model.multilineScrollY = std::max(0.0f, m_model.multilineScrollY - mouse.wheelDelta * 48.0f);
    }

    if (m_model.search.active && std::fabs(mouse.wheelDelta) > 0.01f &&
        PointInRect(mouse.x, mouse.y, m_model.search.listBounds)) {
        m_model.search.scrollOffset = std::max(0.0f, m_model.search.scrollOffset - mouse.wheelDelta * 100.0f);
    }
    if (m_model.search.active && mouse.moved && PointInRect(mouse.x, mouse.y, m_model.search.listBounds)) {
        for (std::size_t i = 0; i < m_model.search.results.size(); ++i) {
            if (PointInRect(mouse.x, mouse.y, m_model.search.results[i].bounds)) {
                m_model.search.selectedResult = i;
                break;
            }
        }
    }

    const auto ev = OverlayInput::Instance().ConsumeTextEditEvents();

    for (const auto& ke : ev.keyEvents) {
        switch (ke.action) {
            case TextKeyAction::Backspace:
                // 有选区则删除选区，否则按 UTF-8 边界删除光标前一个字符
                // Delete the selection if any, else delete the UTF-8 character before the caret
                if (m_model.editingCaret != m_model.editingSelAnchor) {
                    DeleteSelectedText();
                } else if (m_model.editingCaret > 0) {
                    const std::size_t prev = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingBuffer.erase(prev, m_model.editingCaret - prev);
                    m_model.editingCaret = prev;
                    m_model.editingSelAnchor = prev;
                }
                break;

            case TextKeyAction::Delete:
                if (m_model.editingCaret != m_model.editingSelAnchor) {
                    DeleteSelectedText();
                } else if (m_model.editingCaret < m_model.editingBuffer.size()) {
                    const std::size_t next = NextUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                    m_model.editingBuffer.erase(m_model.editingCaret, next - m_model.editingCaret);
                }
                break;

            case TextKeyAction::MoveLeft:
                m_model.editingCaret = PrevUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::MoveRight:
                m_model.editingCaret = NextUtf8Boundary(m_model.editingBuffer, m_model.editingCaret);
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::MoveUp:
                if (m_model.editingMultiline) MoveCaretVertical(-1, ke.shiftHeld);
                break;

            case TextKeyAction::MoveDown:
                if (m_model.editingMultiline) MoveCaretVertical(1, ke.shiftHeld);
                break;

            case TextKeyAction::Home:
                m_model.editingCaret = 0;
                if (!ke.shiftHeld) m_model.editingSelAnchor = 0;
                break;

            case TextKeyAction::End:
                m_model.editingCaret = m_model.editingBuffer.size();
                if (!ke.shiftHeld) m_model.editingSelAnchor = m_model.editingCaret;
                break;

            case TextKeyAction::InsertNewline:
                if (!m_model.editingIsHexColor) {
                    m_model.editingMultiline = true;
                    InsertTextAtCaret("\n", std::max<std::size_t>(maxLen, 512u));
                }
                break;

            case TextKeyAction::SelectAll:
                // 全选：选区锚点置 0，光标移到末尾
                // Select all: anchor to 0, caret to the end
                m_model.editingSelAnchor = 0;
                m_model.editingCaret = m_model.editingBuffer.size();
                break;

            case TextKeyAction::Copy:
            case TextKeyAction::Cut: {
                // 复制/剪切：把选区文本写入系统剪贴板，剪切时额外删除选区
                // Copy/cut: write the selection to the system clipboard; cut also deletes it
                if (m_model.editingSelAnchor != m_model.editingCaret) {
                    const std::size_t lo = std::min(m_model.editingSelAnchor, m_model.editingCaret);
                    const std::size_t hi = std::max(m_model.editingSelAnchor, m_model.editingCaret);
                    OverlayInput::WriteClipboardUtf8(
                        OverlayInput::Instance().GetAttachedWindow(),
                        m_model.editingBuffer.substr(lo, hi - lo));
                    if (ke.action == TextKeyAction::Cut) DeleteSelectedText();
                }
                break;
            }

            case TextKeyAction::Paste: {
                std::string clip = OverlayInput::ReadClipboardUtf8(OverlayInput::Instance().GetAttachedWindow());
                // 统一 CRLF -> LF；单行模式把换行替换为空格
                // Normalize CRLF to LF; newlines are dropped in hex mode and switch to multiline otherwise
                std::string cleaned;
                cleaned.reserve(clip.size());
                for (char c : clip) {
                    if (c == '\r') continue;
                    if (c == '\n') {
                        if (m_model.editingMultiline) {
                            cleaned.push_back('\n');
                        } else if (!m_model.editingIsHexColor && !m_model.editingNumeric) {
                            // 单行输入框粘贴多行内容时将换行折叠为空格，避免意外破坏单行布局
                            // Flatten newlines to spaces when pasting into a single-line box so layout stays single-line
                            cleaned.push_back(' ');
                        }
                        continue;
                    }
                    cleaned.push_back(c);
                }
                InsertTextAtCaret(cleaned, maxLen);
                break;
            }

            case TextKeyAction::Confirm:
                CommitTextEdit();
                return;

            case TextKeyAction::Cancel:
                CancelTextEdit();
                return;
        }
    }

    if (!ev.appendedUtf8.empty()) {
        InsertTextAtCaret(ev.appendedUtf8, maxLen);
    }
    if (!ev.imeCommitted.empty()) {
        InsertTextAtCaret(ev.imeCommitted, maxLen);
    }
    if (m_model.search.active) {
        // 搜索弹窗实时同步查询词，并用上下方向键切换高亮结果
        // Sync search modal query live and allow Up/Down arrows to navigate results
        m_model.search.query = m_model.editingBuffer;
        for (const auto& ke : ev.keyEvents) {
            if (ke.action == TextKeyAction::MoveDown && !m_model.search.results.empty()) {
                if (m_model.search.selectedResult + 1 < m_model.search.results.size()) {
                    ++m_model.search.selectedResult;
                }
            } else if (ke.action == TextKeyAction::MoveUp && m_model.search.selectedResult > 0) {
                --m_model.search.selectedResult;
            }
        }
    }
    m_model.imeComposition = ev.imeComposition;
    m_model.imeCursorPos = ev.imeCursorPos;
    m_model.imeActive = ev.imeActive;
    m_model.imeCandidates = ev.imeCandidates;

    if (ev.confirm) CommitTextEdit();
    else if (ev.cancel) CancelTextEdit();
}

// 把当前详情页（当前页签）的设置重置为默认值，成功时显示状态横幅
// Reset the current detail page (active tab) settings to defaults and show a status banner on success
void UiController::ResetCurrentPageDefaults(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail) return;
    if (ModRegistry::Instance().ResetToDefaults(m_model.activeModIndex, static_cast<int>(m_model.activeTabIndex))) {
        AutoSaveActiveMod();
        m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_reset", "Default settings restored."));
    }
}

// 保存当前模组的设置并请求异步写盘，同时显示状态横幅
// Save the current mod's settings, request an async write, and show a status banner
void UiController::SaveCurrentMod(const std::string& langCode) {
    (void)langCode;
    if (!m_model.inDetail) return;
    ModRegistry::Instance().SaveMod(m_model.activeModIndex);
    HostConfigStore::Instance().RequestAsyncSave();
    m_model.SetStatusBanner(I18nManager::Instance().GetText("cmm_status_saved", "Settings saved."));
}

// 左右方向键调整行值：颜色通道按 5 步进、日期/时间按选中段循环、其余交给注册表交互
// Adjust a row's value with left/right keys: color channels step by 5, date/time cycle the active segment, others delegate to the registry
void UiController::AdjustRowValue(DisplayRow& row, int direction) {
    if (row.item.read_only) return;
    if (row.kind == RowKind::ReorderItem) {
        // 如果是叠加层项，直接调用 MoveOverlayLayerOrder 并让焦点跟随移动
        // If this is an overlay layer item, call MoveOverlayLayerOrder directly and keep focus following the moved row
        if (row.item.key.starts_with("Overlay.Layer:")) {
            const auto rest = row.item.key.substr(14);
            const auto sep = rest.find(':');
            if (sep != std::string::npos) {
                const std::string modId = rest.substr(0, sep);
                const std::string layerId = rest.substr(sep + 1);
                if (ModRegistry::Instance().MoveOverlayLayerOrder(modId, layerId, direction)) {
                    const int nextRow = static_cast<int>(m_model.selectedRowIndex) + (direction < 0 ? -1 : 1);
                    if (nextRow >= 0 && static_cast<std::size_t>(nextRow) < m_model.rows.size() &&
                        m_model.rows[static_cast<std::size_t>(nextRow)].kind == RowKind::ReorderItem) {
                        m_model.selectedRowIndex = static_cast<std::size_t>(nextRow);
                        m_model.ScrollFocusIntoView();
                    }
                    AutoSaveActiveMod();
                }
                return;
            }
        }
        ModRegistry::Instance().InteractWithItem(row.mod_index, row.tab_index, row.sec_index, row.item_index, direction);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        std::uint8_t* chPtr = nullptr;
        // sub_index 0/1/2/3 分别对应 R/G/B/A 通道
        // sub_index 0/1/2/3 maps to the R/G/B/A channel
        switch (row.sub_index) {
            case 0: chPtr = &val.color_val.r; break;
            case 1: chPtr = &val.color_val.g; break;
            case 2: chPtr = &val.color_val.b; break;
            default: chPtr = &val.color_val.a; break;
        }
        *chPtr = static_cast<std::uint8_t>(std::clamp(static_cast<int>(*chPtr) + direction * 5, 0, 255));
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Date) {
        // 日期编辑：activeSegment 决定当前调整 年/月/日 哪一段
        // Date edit: activeSegment decides which segment (year/month/day) is adjusted
        int y = 2026, m = 1, d = 1;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d-%d-%d", &y, &m, &d);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) y = std::clamp(y + direction, 1900, 2100);
        else if (seg == 1) m = ((m - 1 + direction + 12) % 12) + 1;
        // 闰年判定：能被 4 整除且不能被 100 整除，或能被 400 整除
        // Leap year rule: divisible by 4 and not by 100, or divisible by 400
        const bool leap = (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
        const int mdays[] = { 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        const int maxD = mdays[std::clamp(m, 1, 12) - 1];
        if (seg == 2) d = ((d - 1 + direction + maxD) % maxD) + 1;
        d = std::clamp(d, 1, maxD);
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Time) {
        // 时间编辑：activeSegment 决定当前调整 时/分/秒 哪一段
        // Time edit: activeSegment decides which segment (hour/minute/second) is adjusted
        int hh = 12, mm = 0, ss = 0;
        std::sscanf(row.item.current_value.str_val.c_str(), "%d:%d:%d", &hh, &mm, &ss);
        const std::uint8_t seg = m_model.activeSegment % 3u;
        if (seg == 0) hh = (hh + direction + 24) % 24;
        else if (seg == 1) mm = (mm + direction + 60) % 60;
        else ss = (ss + direction + 60) % 60;
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", hh, mm, ss);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, buf);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::CustomRow) {
        // 自绘行按左右方向调整：转发为归一化导航输入动作
        // Custom row adjusted left/right: forward as normalized navigation input action
        const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
        CrimsonCustomInputEvent ev{};
        ev.kind = CRIMSON_INPUT_ACTION;
        ev.action = (direction < 0 ? CRIMSON_NAV_LEFT : CRIMSON_NAV_RIGHT);
        ModRegistry::Instance().DispatchCustomRowInput(row.mod_id, tabKey, row.item.key, ev);
        return;
    }

    if (row.kind == RowKind::MultiSelectOption) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_INT;
        if (row.sub_index < 32u) {
            val.int_val = static_cast<std::int32_t>(static_cast<std::uint32_t>(val.int_val) ^ (1u << row.sub_index));
            const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
            ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
            AutoSaveActiveMod();
        }
        return;
    }

    if (row.kind == RowKind::RangeSlider) {
        float lo = row.item.min_value;
        float hi = row.item.max_value;
        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
        const float step = (row.item.step > 0.0001f) ? row.item.step : 1.0f;
        if (m_model.activeRangeThumb == 0) {
            lo = std::clamp(lo + static_cast<float>(direction) * step, row.item.min_value, hi);
        } else {
            hi = std::clamp(hi + static_cast<float>(direction) * step, lo, row.item.max_value);
        }
        const std::string formatted = crimson::FormatRangeValue(lo, hi, row.item.is_integer);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, formatted);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
        row.kind == RowKind::Dropdown) {
        ModRegistry::Instance().InteractWithItem(
            row.mod_index, row.tab_index, row.sec_index, row.item_index, direction);
        AutoSaveActiveMod();
    }
}

// 根据虚拟鼠标 X 坐标设置滑块/颜色通道值（0..1 比例映射到取值范围，并按步长对齐）
// Set a slider/color-channel value from the virtual mouse X (map the 0..1 ratio into the value range, snapped to step)
void UiController::SetSliderFromMouseX(DisplayRow& row, float virtualMouseX) {
    if (row.item.read_only) return;
    const float trackW = row.sliderTrackBounds.right - row.sliderTrackBounds.left;
    if (trackW <= 1.0f) return;
    const float ratio = std::clamp((virtualMouseX - row.sliderTrackBounds.left) / trackW, 0.0f, 1.0f);
    const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();

    if (row.kind == RowKind::ColorChannel) {
        auto val = row.item.current_value;
        val.type = CRIMSON_VALUE_COLOR;
        const auto v = static_cast<std::uint8_t>(std::lround(ratio * 255.0f));
        if (row.sub_index == 0) val.color_val.r = v;
        else if (row.sub_index == 1) val.color_val.g = v;
        else if (row.sub_index == 2) val.color_val.b = v;
        else val.color_val.a = v;
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, val);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::Slider) {
        const float range = row.item.max_value - row.item.min_value;
        float v = row.item.min_value + ratio * range;
        if (row.item.step > 0.0001f) {
            // 按 step 步长对齐数值
            // Snap the value to the item's step increment
            v = row.item.min_value + std::round((v - row.item.min_value) / row.item.step) * row.item.step;
        }
        v = std::clamp(v, row.item.min_value, row.item.max_value);
        auto newVal = row.item.current_value;
        if (row.item.is_integer || newVal.type == CRIMSON_VALUE_INT) {
            newVal.type = CRIMSON_VALUE_INT;
            newVal.int_val = static_cast<std::int32_t>(std::lround(v));
        } else {
            newVal.type = CRIMSON_VALUE_FLOAT;
            newVal.float_val = v;
        }
        ModRegistry::Instance().ApplySettingChange(row.mod_id, tabKey, row.item.key, newVal);
        AutoSaveActiveMod();
        return;
    }

    if (row.kind == RowKind::RangeSlider) {
        float lo = row.item.min_value;
        float hi = row.item.max_value;
        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
        const float range = row.item.max_value - row.item.min_value;
        float v = row.item.min_value + ratio * range;
        if (row.item.step > 0.0001f) {
            v = row.item.min_value + std::round((v - row.item.min_value) / row.item.step) * row.item.step;
        }
        if (m_model.draggedRangeThumb == 0) {
            lo = std::clamp(v, row.item.min_value, hi);
        } else {
            hi = std::clamp(v, lo, row.item.max_value);
        }
        const std::string formatted = crimson::FormatRangeValue(lo, hi, row.item.is_integer);
        ModRegistry::Instance().SetItemTextValue(row.mod_index, row.tab_index, row.sec_index, row.item_index, formatted);
        AutoSaveActiveMod();
    }
}

// 激活（确认）当前行：模组头进入详情页，其余按行类型触发对应的交互/编辑模式
// Activate the current row: a mod header enters its detail page, other row kinds trigger their own interaction or edit mode
void UiController::ActivateRow(DisplayRow& row) {
    if (row.kind == RowKind::ModHeader) {
        m_model.savedListIndex = m_model.selectedRowIndex;
        m_model.activeModId = row.mod_id;
        m_model.activeModIndex = row.mod_index;
        m_model.activeTabIndex = 0;
        m_model.selectedRowIndex = 0;
        m_model.scrollOffset = 0.0f;
        m_model.targetScrollOffset = 0.0f;
        m_model.inDetail = true;
        return;
    }
    if (row.kind == RowKind::Section && row.collapsible) {
        const auto mods = ModRegistry::Instance().GetModsSnapshot();
        if (row.mod_index < mods.size() && row.tab_index < mods[row.mod_index].tabs.size() &&
            row.sec_index < mods[row.mod_index].tabs[row.tab_index].sections.size()) {
            const auto& tab = mods[row.mod_index].tabs[row.tab_index];
            const auto& sec = tab.sections[row.sec_index];
            const std::string secKey = row.mod_id + ":" + tab.key + ":" + sec.key;
            if (m_model.toggledSections.contains(secKey)) m_model.toggledSections.erase(secKey);
            else m_model.toggledSections.insert(secKey);
        }
        return;
    }
    if (row.item.read_only) return;

    switch (row.kind) {
        case RowKind::Button:
            if (!row.item.confirm_message.empty()) {
                // 按钮配置了确认弹窗属性：弹出原生风格自定义确认框，用户确认后再执行回调
                // Button has confirm_message configured: open native custom confirm modal before firing callbacks
                auto& cm = m_model.confirmModal;
                cm.active = true;
                cm.purpose = ConfirmModalPurpose::ButtonAction;
                cm.title_utf8 = row.item.confirm_title.empty() ? row.title_utf8 : row.item.confirm_title;
                cm.message_utf8 = row.item.confirm_message;
                cm.yes_text_utf8 = row.item.confirm_yes_text;
                cm.no_text_utf8 = row.item.confirm_no_text;
                cm.selectedButton = 0;
                cm.mod_index = row.mod_index;
                cm.tab_index = row.tab_index;
                cm.sec_index = row.sec_index;
                cm.item_index = row.item_index;
                cm.pendingFilePath.clear();
                break;
            }
            ModRegistry::Instance().InteractWithItem(row.mod_index, row.tab_index, row.sec_index, row.item_index, 0);
            AutoSaveActiveMod();
            break;

        case RowKind::Toggle:
        case RowKind::EmptyRow:
        case RowKind::Dropdown:
        case RowKind::ReorderItem:
            if (row.item.key.starts_with("Overlay.Layer:")) {
                const auto rest = row.item.key.substr(14);
                const auto sep = rest.find(':');
                if (sep != std::string::npos) {
                    const std::string modId = rest.substr(0, sep);
                    const std::string layerId = rest.substr(sep + 1);
                    const bool nextEn = !row.item.current_value.bool_val;
                    ModRegistry::Instance().SetOverlayLayerEnabled(modId, layerId, nextEn);
                    AutoSaveActiveMod();
                    break;
                }
            }
            ModRegistry::Instance().InteractWithItem(row.mod_index, row.tab_index, row.sec_index, row.item_index, 0);
            AutoSaveActiveMod();
            break;

        case RowKind::Keybind:
            // 键盘绑定：进入仅键盘的录制捕获模式
            // Keyboard binding: start capture in keyboard-only mode
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::KeyboardOnly);
            break;

        case RowKind::GamepadBind:
            // 手柄绑定：进入仅手柄的录制捕获模式
            // Gamepad binding: start capture in gamepad-only mode
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.capturingRowIndex = m_model.selectedRowIndex;
            OverlayInput::Instance().StartKeybindCapture(KeybindCaptureMode::GamepadOnly);
            break;

        case RowKind::CustomRow: {
            // 自绘行激活：转发为归一化导航确认输入动作
            // Custom row activated: forward as normalized navigation confirm input action
            const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
            CrimsonCustomInputEvent ev{};
            ev.kind = CRIMSON_INPUT_ACTION;
            ev.action = CRIMSON_NAV_ACTIVATE;
            ModRegistry::Instance().DispatchCustomRowInput(row.mod_id, tabKey, row.item.key, ev);
            break;
        }

        case RowKind::ColorHeader: {
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            const std::string key = row.mod_id + ":" + row.item.key;
            // 展开/收起该颜色的 RGBA 通道子行
            // Toggle the expanded RGBA channel sub-rows of this color
            if (m_model.expandedColors.contains(key)) m_model.expandedColors.erase(key);
            else m_model.expandedColors.insert(key);
            break;
        }

        case RowKind::MultiSelectHeader: {
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            const std::string key = row.mod_id + ":" + row.item.key;
            if (m_model.expandedMultiSelects.contains(key)) m_model.expandedMultiSelects.erase(key);
            else m_model.expandedMultiSelects.insert(key);
            break;
        }

        case RowKind::MultiSelectOption:
            AdjustRowValue(row, 1);
            break;

        case RowKind::RangeSlider:
            // 键盘/手柄按确认键切换当前调节的下界 (min) / 上界 (max) 游标
            // Keyboard/gamepad activate switches between adjusting the low (min) and high (max) thumb
            m_model.activeRangeThumb = (m_model.activeRangeThumb == 0u) ? 1u : 0u;
            break;

        case RowKind::FilePath:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            OpenFileBrowserForRow(row);
            break;

        case RowKind::Number:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = true;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = FormatItemValueText(row.item);
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                             HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
            m_model.virtualKeyboard.shiftOn = false;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = 0;
            OverlayInput::Instance().SetTextEditing(true, false);
            break;

        case RowKind::Date:
        case RowKind::Time:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            // 手柄/键盘按下确认键：循环切换 年/月/日 或 时/分/秒 当前调节的分段（绝非文本输入框，保证手柄完全可控）
            // Gamepad/keyboard activate: cycle the active segment (Year/Month/Day or Hour/Minute/Second) (never an edit box, fully gamepad-controllable)
            m_model.activeSegment = (m_model.activeSegment + 1u) % 3u;
            break;

        case RowKind::Text:
            ModRegistry::Instance().NotifyItemActivated(row.mod_index, row.tab_index, row.sec_index, row.item_index);
            m_model.isEditingText = true;
            m_model.editingMultiline = row.is_multiline_text;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = row.item.current_value.str_val;
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            m_model.multilineScrollY = 0.0f;
            m_model.multilineModal.active = row.is_multiline_text;
            m_model.multilineModal.title_utf8 = row.title_utf8;
            m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                             HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
            m_model.virtualKeyboard.shiftOn = false;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = 0;
            OverlayInput::Instance().SetTextEditing(true, m_model.editingMultiline);
            break;

        case RowKind::ColorHex:
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = true;
            m_model.editingRowIndex = m_model.selectedRowIndex;
            m_model.editingBuffer = FormatItemValueText(row.item);
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                             HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
            m_model.virtualKeyboard.shiftOn = false;
            m_model.virtualKeyboard.selectedRow = 0;
            m_model.virtualKeyboard.selectedCol = 0;
            OverlayInput::Instance().SetTextEditing(true, false);
            break;

        default:
            break;
    }
}

// 计算一帧的全部布局：页签栏、行列表（含视口裁剪剔除）、滚动条与底部按键提示栏的包围盒
// Compute the full frame layout: tab bar, row list (with viewport culling), scrollbar and bottom keyguide bar bounds
void UiController::ComputeLayout(const ViewportMetrics& vp, InputDevice dev, const std::string& langCode) {
    m_model.visibleListHeight = vp.ListHeight();
    m_model.prevTabGuideBounds = {0, 0, 0, 0};
    m_model.nextTabGuideBounds = {0, 0, 0, 0};

    const bool showTabNavGuides = (dev == InputDevice::Gamepad) && m_model.inDetail && m_model.tabs.size() > 1u;
    // [GameCSS] tabbar.css:44,47 .sub-item-list-wrap left:50px + #TabbarItemListWrap left:15px + margin-left:20px = 85px，与实机页签左缘像素一致
    // [GameCSS] tabbar.css:44,47 .sub-item-list-wrap left:50px + #TabbarItemListWrap left:15px + margin-left:20px = 85px, matching live tab left alignment
    float tabX = 85.0f;
    if (showTabNavGuides) {
        const float guideY = Layout::kTabbarTop + (Layout::kTabbarHeight - Layout::kTabKeyguideSize) * 0.5f;
        m_model.prevTabGuideBounds = D2D1::RectF(Layout::kTabbarLeft, guideY,
                                                 Layout::kTabbarLeft + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
        tabX = Layout::kTabbarLeft + Layout::kTabKeyguideSize + 20.0f;
    }

    for (auto& tab : m_model.tabs) {
        const std::wstring wt = Utf8ToWide(tab.display_title);
        const float measured = m_theme.MeasureTextWidth(wt, m_theme.FormatTab(), Layout::kTabMaxWidth);
        // [GameCSS] tabbar.css:76 .sub-tabbar-header-text width:160px；等宽 160px 分栏，超长本地化文本才适度撑宽
        // [GameCSS] tabbar.css:76 .sub-tabbar-header-text width:160px; uniform 160px tab cells matching live game spacing, expanding only for long translations
        const float tw = std::clamp(std::max(160.0f, measured + 28.0f), 160.0f, Layout::kTabMaxWidth);
        if (tabX + tw > vp.viewW - 180.0f) {
            // 超出右侧 180px 边界的页签直接隐藏（包围盒置空）
            // Tabs overflowing the right 180px margin are hidden (bounds zeroed)
            tab.bounds = {0, 0, 0, 0};
            continue;
        }
        tab.bounds = D2D1::RectF(tabX, Layout::kTabbarTop, tabX + tw, Layout::kTabbarTop + Layout::kTabbarHeight);
        tabX += tw + 2.0f;
    }

    if (showTabNavGuides) {
        const float guideY = Layout::kTabbarTop + (Layout::kTabbarHeight - Layout::kTabKeyguideSize) * 0.5f;
        m_model.nextTabGuideBounds = D2D1::RectF(tabX + 8.0f, guideY,
                                                 tabX + 8.0f + Layout::kTabKeyguideSize, guideY + Layout::kTabKeyguideSize);
    }

    // 真实精确计算长文本排版高度（严格使用 DirectWrite 文本布局度量，杜绝字符估算误差；计算后缓存避免每帧重复创建）
    // Accurately measure true layout height of long text (strictly uses DirectWrite metrics, cached to avoid recreating every frame)
    for (auto& row : m_model.rows) {
        if (row.kind == RowKind::LongText && !row.height_computed) {
            std::wstring combined = Utf8ToWide(row.title_utf8);
            const std::wstring body = Utf8ToWide(row.desc_utf8);
            if (!body.empty()) {
                if (!combined.empty()) combined += L"\n\n";
                combined += body;
            }
            const float textW = Layout::kListWidth - 48.0f;
            IDWriteTextLayout* layout = nullptr;
            if (m_theme.DWriteFactory() && m_theme.FormatDescBody()) {
                if (SUCCEEDED(m_theme.DWriteFactory()->CreateTextLayout(
                        combined.c_str(), static_cast<UINT32>(combined.size()),
                        m_theme.FormatDescBody(), textW, 20000.0f, &layout))) {
                    DWRITE_TEXT_METRICS tm{};
                    if (SUCCEEDED(layout->GetMetrics(&tm))) {
                        // 真实排版计算高度 + 上下各 16px 内边距（最小 53px）
                        // True formatted layout height + 16px top/bottom padding (min 53px)
                        row.row_height = std::max(53.0f, std::ceil(tm.height) + 32.0f);
                        row.height_computed = true;
                    }
                    layout->Release();
                }
            }
        }
    }

    m_model.totalContentHeight = 0.0f;
    for (const auto& row : m_model.rows) {
        m_model.totalContentHeight += row.row_height + Layout::kRowGap;
    }
    const float listTop = vp.ListTop();
    const float listBottom = vp.ListBottom();
    const float listHeight = vp.ListHeight();
    m_model.visibleListHeight = listHeight;
    const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
    m_model.targetScrollOffset = std::clamp(m_model.targetScrollOffset, 0.0f, maxScroll);
    // 滚动平滑：当前偏移向目标偏移靠拢 35%，剩余差值小于 0.5px 时直接吸附
    // Smooth scrolling: ease the current offset 35% toward the target; snap when the remaining delta < 0.5px
    m_model.scrollOffset += (m_model.targetScrollOffset - m_model.scrollOffset) * 0.35f;
    if (std::fabs(m_model.targetScrollOffset - m_model.scrollOffset) < 0.5f) {
        m_model.scrollOffset = m_model.targetScrollOffset;
    }

    float y = std::floor(listTop - m_model.scrollOffset);
    for (auto& row : m_model.rows) {
        const float h = row.row_height;
        const D2D1_RECT_F full = D2D1::RectF(Layout::kListLeft, y, Layout::kListLeft + Layout::kListWidth, y + h);
        y += h + Layout::kRowGap;

        if (full.bottom < listTop || full.top > listBottom) {
            // 视口外的行直接剔除（包围盒置空，渲染时跳过）
            // Rows outside the viewport are culled (bounds zeroed, skipped when rendering)
            row.bounds = {0, 0, 0, 0};
            row.controlBounds = {0, 0, 0, 0};
            row.leftArrowBounds = {0, 0, 0, 0};
            row.rightArrowBounds = {0, 0, 0, 0};
            row.sliderTrackBounds = {0, 0, 0, 0};
            row.inlineBtnBounds = {0, 0, 0, 0};
            row.upArrowBounds = {0, 0, 0, 0};
            row.downArrowBounds = {0, 0, 0, 0};
            row.toggleBounds = {0, 0, 0, 0};
            continue;
        }

        row.bounds = full;
        const float ctrlLeft = full.right - Layout::kControlColW;
        const float ctrlRight = full.right;
        row.controlBounds = D2D1::RectF(ctrlLeft, full.top, ctrlRight, full.bottom);

        const float arrowTop = std::floor(full.top + (h - Layout::kArrowH) * 0.5f);
        row.leftArrowBounds = D2D1::RectF(ctrlLeft + Layout::kArrowMargin, arrowTop,
                                          ctrlLeft + Layout::kArrowMargin + Layout::kArrowW, arrowTop + Layout::kArrowH);
        row.rightArrowBounds = D2D1::RectF(ctrlRight - Layout::kArrowMargin - Layout::kArrowW, arrowTop,
                                           ctrlRight - Layout::kArrowMargin, arrowTop + Layout::kArrowH);
        if (row.kind == RowKind::Button) {
            row.inlineBtnBounds = D2D1::RectF(ctrlRight - 200.0f, full.top + 9.0f,
                                              ctrlRight - 20.0f, full.bottom - 9.0f);
        } else {
            row.inlineBtnBounds = {0, 0, 0, 0};
        }

        if (row.kind == RowKind::ReorderItem) {
            // [GameCSS] settingsview.css:39-41 使用原生 24x33 左右箭头布局排序区域，右侧保留开关与分页点点击区
            // [GameCSS] settingsview.css:39-41 use native 24x33 left/right arrows for ordering, with the toggle area on the right
            row.upArrowBounds = D2D1::RectF(ctrlLeft + Layout::kArrowMargin, arrowTop,
                                            ctrlLeft + Layout::kArrowMargin + Layout::kArrowW, arrowTop + Layout::kArrowH);
            row.downArrowBounds = D2D1::RectF(ctrlLeft + 150.0f, arrowTop,
                                              ctrlLeft + 150.0f + Layout::kArrowW, arrowTop + Layout::kArrowH);
            row.toggleBounds = D2D1::RectF(ctrlLeft + 210.0f, full.top + 4.0f,
                                           ctrlRight - 20.0f, full.bottom - 4.0f);
        } else {
            row.upArrowBounds = {0, 0, 0, 0};
            row.downArrowBounds = {0, 0, 0, 0};
            row.toggleBounds = {0, 0, 0, 0};
        }

        if (row.kind == RowKind::Slider || row.kind == RowKind::ColorChannel) {
            constexpr float kTrackHitH = 22.0f;
            // [GameCSS] selection.css #ReflectSliderSlideContainer：150px gauge + 10px + 数值在 400px 控件列居中
            // [GameCSS] selection.css #ReflectSliderSlideContainer: 150px gauge + 10px + value centered in the 400px control column
            const float trackLeft = std::floor(ctrlLeft + 88.0f);
            const float trackRight = trackLeft + Layout::kGaugeWidth;
            const float trackTop = full.top + (h - kTrackHitH) * 0.5f;
            row.sliderTrackBounds = D2D1::RectF(trackLeft, trackTop, trackRight, trackTop + kTrackHitH);
        } else if (row.kind == RowKind::RangeSlider) {
            constexpr float kTrackHitH = 22.0f;
            const float trackLeft = std::floor(ctrlLeft + 24.0f);
            const float trackRight = trackLeft + Layout::kGaugeWidth;
            const float trackTop = full.top + (h - kTrackHitH) * 0.5f;
            row.sliderTrackBounds = D2D1::RectF(trackLeft, trackTop, trackRight, trackTop + kTrackHitH);
        } else {
            row.sliderTrackBounds = {0, 0, 0, 0};
        }
    }

    // 收集屏幕视口内可见设置项快照，供 Mod 通过 CrimsonModMenu_GetVisibleItems 实时查询
    // Collect visible setting items within the viewport for mods querying via CrimsonModMenu_GetVisibleItems
    {
        std::vector<VisibleItemRecord> visibleRecs;
        const std::string curTabKey = (m_model.activeTabIndex < m_model.tabs.size()) ? m_model.tabs[m_model.activeTabIndex].tab_key : "";
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            const auto& r = m_model.rows[i];
            if (r.bounds.bottom > r.bounds.top && r.bounds.bottom >= listTop && r.bounds.top <= listBottom) {
                visibleRecs.push_back({
                    curTabKey,
                    r.item.key,
                    r.bounds.top,
                    r.bounds.bottom,
                    (i == m_model.selectedRowIndex),
                    false
                });
            }
        }
        ModRegistry::Instance().UpdateVisibleItemsSnapshot(m_model.activeModId, std::move(visibleRecs));

        // 跟踪自绘行焦点进入与离开生命周期事件
        // Track custom-row focus enter and exit lifecycle events
        std::string newFocusedModId;
        std::string newFocusedTabKey;
        std::string newFocusedItemKey;
        if (m_model.selectedRowIndex < m_model.rows.size()) {
            const auto& sr = m_model.rows[m_model.selectedRowIndex];
            if (sr.kind == RowKind::CustomRow) {
                newFocusedModId = sr.mod_id;
                newFocusedTabKey = curTabKey;
                newFocusedItemKey = sr.item.key;
            }
        }
        if (m_model.focusedCustomRowItemKey != newFocusedItemKey || m_model.focusedCustomRowModId != newFocusedModId) {
            if (!m_model.focusedCustomRowItemKey.empty()) {
                ModRegistry::Instance().NotifyCustomRowExit(m_model.focusedCustomRowModId, m_model.focusedCustomRowTabKey, m_model.focusedCustomRowItemKey);
            }
            m_model.focusedCustomRowModId = newFocusedModId;
            m_model.focusedCustomRowTabKey = newFocusedTabKey;
            m_model.focusedCustomRowItemKey = newFocusedItemKey;
            if (!m_model.focusedCustomRowItemKey.empty()) {
                ModRegistry::Instance().NotifyCustomRowEnter(m_model.focusedCustomRowModId, m_model.focusedCustomRowTabKey, m_model.focusedCustomRowItemKey);
            }
        }
    }

    // 居中弹窗式搜索面板布局（与主列表/页签完全解耦）
    // Centered spotlight search modal layout (completely decoupled from list and tabbar)
    if (m_model.search.active) {
        auto& sb = m_model.search;
        const float mw = 780.0f;
        const float mh = m_model.virtualKeyboard.active ? 340.0f : 520.0f;
        const float cx = std::floor(vp.viewW * 0.5f);
        const float top = m_model.virtualKeyboard.active ? 96.0f : std::floor((vp.viewH - mh) * 0.38f);
        const float left = std::floor(cx - mw * 0.5f);
        sb.panelBounds = D2D1::RectF(left, top, left + mw, top + mh);
        sb.barBounds = D2D1::RectF(left + 22.0f, top + 20.0f, left + mw - 22.0f, top + 66.0f);
        sb.clearBtnBounds = D2D1::RectF(sb.barBounds.right - 38.0f, sb.barBounds.top, sb.barBounds.right, sb.barBounds.bottom);
        sb.listBounds = D2D1::RectF(left + 22.0f, sb.barBounds.bottom + 22.0f, left + mw - 22.0f, top + mh - 20.0f);

        const float rowH = 48.0f;
        const float rowStride = rowH + 4.0f;
        const float visH = std::max(40.0f, sb.listBounds.bottom - sb.listBounds.top);
        const float maxS = std::max(0.0f, static_cast<float>(sb.results.size()) * rowStride - visH);
        const float selTop = static_cast<float>(sb.selectedResult) * rowStride;
        if (selTop < sb.scrollOffset) sb.scrollOffset = selTop;
        else if (selTop + rowH > sb.scrollOffset + visH) sb.scrollOffset = selTop + rowH - visH;
        sb.scrollOffset = std::clamp(sb.scrollOffset, 0.0f, maxS);

        float ry = std::floor(sb.listBounds.top - sb.scrollOffset);
        for (auto& r : sb.results) {
            r.bounds = D2D1::RectF(sb.listBounds.left, ry, sb.listBounds.right, ry + rowH);
            ry += rowStride;
        }
    } else {
        m_model.search.panelBounds = {0, 0, 0, 0};
        m_model.search.barBounds = {0, 0, 0, 0};
        m_model.search.clearBtnBounds = {0, 0, 0, 0};
        m_model.search.listBounds = {0, 0, 0, 0};
    }

    // 多行文本编辑模态框几何布局（对齐游戏 ModalMessageView 宽幅横带布局）
    // Multiline text editor modal geometry layout (aligned with game ModalMessageView wide ribbon layout)
    if (m_model.multilineModal.active) {
        const float mw = 1100.0f;
        const float mh = m_model.virtualKeyboard.active ? 350.0f : 480.0f;
        const float cx = std::floor(vp.viewW * 0.5f);
        const float top = m_model.virtualKeyboard.active ? 96.0f : std::floor((vp.viewH - mh) * 0.48f);
        const float left = std::floor(cx - mw * 0.5f);
        m_model.multilineModal.panelBounds = D2D1::RectF(left, top, left + mw, top + mh);
        m_model.multilineModal.editorBounds = D2D1::RectF(cx - 410.0f, top + 66.0f, cx + 410.0f, top + mh - 74.0f);
        const float btnW = 190.0f;
        const float btnH = 44.0f;
        const float btnGap = 36.0f;
        const float by = top + mh - 54.0f;
        m_model.multilineModal.confirmBtnBounds = D2D1::RectF(cx - btnW - btnGap * 0.5f, by, cx - btnGap * 0.5f, by + btnH);
        m_model.multilineModal.cancelBtnBounds = D2D1::RectF(cx + btnGap * 0.5f, by, cx + btnW + btnGap * 0.5f, by + btnH);
    }

    // 通用确认弹窗几何布局（对齐游戏 ModalMessageView：1100px 宽幅横带 + 底部 60px 键位提示动作栏）
    // Generic confirm modal geometry layout (aligned with game ModalMessageView: 1100px wide ribbon + 60px bottom keyguide action strip)
    if (m_model.confirmModal.active) {
        const float cx = std::floor(vp.viewW * 0.5f);
        const float cy = std::floor(vp.viewH * 0.5f);
        m_model.confirmModal.panelBounds = D2D1::RectF(cx - 550.0f, cy - 116.0f, cx + 550.0f, cy + 116.0f);
        const float btnW = 190.0f;
        const float btnH = 44.0f;
        const float btnGap = 36.0f;
        const float by = std::floor(cy + 64.0f);
        m_model.confirmModal.buttonBounds[0] = D2D1::RectF(cx - btnW - btnGap * 0.5f, by, cx - btnGap * 0.5f, by + btnH);
        m_model.confirmModal.buttonBounds[1] = D2D1::RectF(cx + btnGap * 0.5f, by, cx + btnW + btnGap * 0.5f, by + btnH);
    }

    // 游戏设置风格全屏文件浏览器布局（去除无用页签栏，顶部驱器枚举 + 路径条，左栏与设置列表完全对齐含平滑滚动与原生可拖拽滚动条）
    // Full-screen game-settings-styled file browser layout (no redundant tabbar; top drive enum + path bar, left list aligned to settings list with smooth scroll & draggable scrollbar)
    if (m_model.fileBrowser.active) {
        auto& fb = m_model.fileBrowser;
        fb.panelBounds = D2D1::RectF(0.0f, 0.0f, vp.viewW, vp.viewH);

        // 顶部路径导航条（y = 78..112，取代无用页签栏）：原生左右箭头盘符枚举器 + ↑ 上级目录按钮
        // Top path navigation bar (y = 78..112, replacing redundant tabbar): native L/R drive enum + Up directory button
        const float headerTop = 78.0f;
        const float headerH = 34.0f;
        fb.driveLeftBounds = D2D1::RectF(Layout::kListLeft, headerTop, Layout::kListLeft + 24.0f, headerTop + headerH);
        fb.driveLabelBounds = D2D1::RectF(fb.driveLeftBounds.right + 4.0f, headerTop, fb.driveLeftBounds.right + 64.0f, headerTop + headerH);
        fb.driveRightBounds = D2D1::RectF(fb.driveLabelBounds.right + 4.0f, headerTop, fb.driveLabelBounds.right + 28.0f, headerTop + headerH);
        fb.upBtnBounds = D2D1::RectF(fb.driveRightBounds.right + 16.0f, headerTop, fb.driveRightBounds.right + 64.0f, headerTop + headerH);

        // 左栏主体：与主设置列表完全一致的 y = listTop..listBottom 区域 + 平滑滚动 + 原生可拖拽滚动条
        // Left list body: identical y = listTop..listBottom bounds as settings list + smooth scroll + draggable native scrollbar
        fb.listBounds = D2D1::RectF(Layout::kListLeft, listTop, Layout::kListLeft + Layout::kListWidth, listBottom);
        const float itemH = Layout::kRowHeight;
        const float itemStride = itemH + Layout::kRowGap;
        const float totalH = static_cast<float>(fb.entries.size()) * itemStride;
        const float maxFbScroll = std::max(0.0f, totalH - listHeight);
        fb.targetScrollOffset = std::clamp(fb.targetScrollOffset, 0.0f, maxFbScroll);
        fb.scrollOffset += (fb.targetScrollOffset - fb.scrollOffset) * 0.35f;
        if (std::fabs(fb.targetScrollOffset - fb.scrollOffset) < 0.5f) {
            fb.scrollOffset = fb.targetScrollOffset;
        }
        float ey = std::floor(fb.listBounds.top - fb.scrollOffset);
        for (auto& e : fb.entries) {
            e.bounds = D2D1::RectF(fb.listBounds.left, ey, fb.listBounds.right, ey + itemH);
            ey += itemStride;
        }

        if (totalH > listHeight) {
            const float thumbH = std::max(44.0f, std::floor(listHeight * (listHeight / totalH)));
            const float thumbY = std::floor(listTop + (maxFbScroll > 0.0f ? (fb.scrollOffset / maxFbScroll) * (listHeight - thumbH) : 0.0f));
            const float trackX = Layout::kListLeft + Layout::kListWidth + 8.0f;
            fb.scrollbarTrackBounds = D2D1::RectF(trackX - 6.0f, listTop, trackX + 8.0f, listBottom);
            fb.scrollbarThumbBounds = D2D1::RectF(trackX - 2.0f, thumbY, trackX + 3.0f, thumbY + thumbH);
        } else {
            fb.scrollbarTrackBounds = {0, 0, 0, 0};
            fb.scrollbarThumbBounds = {0, 0, 0, 0};
        }

        // [GameCSS] settingsview.css:35 右侧详情检查器：信息区、统一文件名输入框、确认/取消按钮
        // [GameCSS] settingsview.css:35 right details inspector: info block, unified filename input box, Confirm/Cancel buttons
        const float dLeft = vp.DescLeft();
        const float dRight = dLeft + 455.0f;
        const float dW = 455.0f;
        const bool showFileName = (fb.mode != CRIMSON_FILE_SELECT_FOLDER);
        if (showFileName) {
            fb.fileNameBounds = D2D1::RectF(dLeft, listTop + 250.0f, dRight, listTop + 296.0f);
        } else {
            fb.fileNameBounds = {0, 0, 0, 0};
        }
        const float btnW = std::floor((dW - 16.0f) * 0.5f);
        const float btnY = showFileName ? (listTop + 322.0f) : (listTop + 250.0f);
        fb.confirmBtnBounds = D2D1::RectF(dLeft, btnY, dLeft + btnW, btnY + 46.0f);
        fb.cancelBtnBounds = D2D1::RectF(dLeft + btnW + 16.0f, btnY, dRight, btnY + 46.0f);
    }

    // 保存提示弹窗几何布局（对齐游戏 ModalMessageView：1100px 宽幅横带 + 底部 60px 键位提示动作栏）
    // Save-prompt modal geometry layout (aligned with game ModalMessageView: 1100px wide ribbon + 60px bottom keyguide action strip)
    if (m_model.savePrompt.active) {
        const float cx = std::floor(vp.viewW * 0.5f);
        const float cy = std::floor(vp.viewH * 0.5f);
        m_model.savePrompt.panelBounds = D2D1::RectF(cx - 550.0f, cy - 116.0f, cx + 550.0f, cy + 116.0f);
        const float btnW = 190.0f;
        const float btnH = 44.0f;
        const float btnGap = 28.0f;
        const float totalW = 3.0f * btnW + 2.0f * btnGap;
        const float startX = std::floor(cx - totalW * 0.5f);
        const float by = std::floor(cy + 64.0f);
        for (int i = 0; i < 3; ++i) {
            const float bx = startX + i * (btnW + btnGap);
            m_model.savePrompt.buttonBounds[i] = D2D1::RectF(bx, by, bx + btnW, by + btnH);
        }
    }

    // [GameCSS] cdcommon.css 滚动条几何：1px 轨道在 listRight+8，5px 滑块以轨道为中心（listRight+6 .. +11）
    // [GameCSS] cdcommon.css scrollbar geometry: 1px track at listRight+8, 5px thumb centered on the track (listRight+6 .. +11)
    if (m_model.totalContentHeight > listHeight) {
        // 滑块高度按可见比例计算，最小 44px
        // Thumb height scales with the visible ratio, minimum 44px
        const float thumbH = std::max(44.0f, std::floor(listHeight * (listHeight / m_model.totalContentHeight)));
        const float thumbY = std::floor(listTop + (maxScroll > 0.0f ? (m_model.scrollOffset / maxScroll) * (listHeight - thumbH) : 0.0f));
        const float trackX = Layout::kListLeft + Layout::kListWidth + 8.0f;
        m_model.scrollbarTrackBounds = D2D1::RectF(trackX - 6.0f, listTop, trackX + 8.0f, listBottom);
        m_model.scrollbarThumbBounds = D2D1::RectF(trackX - 2.0f, thumbY, trackX + 3.0f, thumbY + thumbH);
    } else {
        m_model.scrollbarTrackBounds = {0, 0, 0, 0};
        m_model.scrollbarThumbBounds = {0, 0, 0, 0};
    }

    // 手柄虚拟键盘与虚拟手柄测试面板布局
    // Gamepad virtual keyboard and virtual gamepad test panel layouts
    BuildVirtualKeyboardLayout(vp);
    BuildVirtualGamepadLayout(vp);

    // 底部按键提示栏（锚定到视口底部 vp.KeyguideY()；支持录制热键、编辑文本与常规浏览全场景标准化按键按钮）
    // Bottom keyguide bar (anchored to vp.KeyguideY() at the viewport bottom; supports standardized buttons for capture, text edit and browsing)
    m_model.keyguides.clear();
    const bool pad = (dev == InputDevice::Gamepad);
    // 生成按键图标（手柄设备取手柄图集位，否则取键盘图集位）
    // Build a key icon rect (gamepad atlas bit for pads, keyboard atlas entry for VK codes)
    auto makeKey = [&](unsigned vk, unsigned padBit) {
        if (pad) {
            const KeyIconRect r = PadIconRectForBit(padBit);
            return std::make_pair(AtlasId::Keyguide00, D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h));
        }
        const KeyIconRect r = KeyIconRectForVK(vk);
        return std::make_pair(AtlasId::Keyguide01, D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h));
    };

    const std::wstring lblSelect  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_select", "Select"));
    const std::wstring lblToggle  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_toggle", "Toggle"));
    const std::wstring lblReorder = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_reorder", "Reorder"));
    const std::wstring lblRestore = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_restore", "Restore"));
    const std::wstring lblSave    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_save", "Save"));
    const std::wstring lblBack    = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_back", "Back"));
    const std::wstring lblClose   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_close", "Close"));
    const std::wstring lblClear   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_clear", "Clear"));
    const std::wstring lblCancel  = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_cancel", "Cancel"));
    const std::wstring lblConfirm = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_confirm", "Confirm"));
    const std::wstring lblNewline = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_newline", "Newline"));

    if (m_model.savePrompt.active) {
        // 保存询问弹窗激活时，快捷键直接呈现在弹窗各按钮内，底部不再重复显示主页面提示
        // While the save-prompt modal is active, hotkeys are shown directly on modal buttons; suppress main-page keyguides
    } else if (m_model.capturingRowIndex != SIZE_MAX) {
        // 热键录制态：显示标准化的 清除 与 取消 按钮
        // Keybind capture state: show standardized Clear and Cancel buttons
        const auto kClr = makeKey(VK_DELETE, 15);
        const auto kBck = makeKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kClr.first, kClr.second, lblClear, OverlayAction::ResetDefault, {} });
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
    } else if (m_model.isEditingText) {
        // 文本编辑态：虚拟键盘激活时显示完整手柄操作提示，否则显示标准保存/换行/取消
        // Text editing state: show full gamepad virtual-keyboard prompts when active, else standard save/newline/cancel
        const auto kBck = makeKey(VK_ESCAPE, 13);
        if (m_model.virtualKeyboard.active) {
            const std::wstring lblInput = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_input", "Input"));
            const std::wstring lblBksp  = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_backspace", "Backspace"));
            const std::wstring lblShift = Utf8ToWide(I18nManager::Instance().GetText("cmm_vk_shift", "Shift"));
            const auto kInp = makeKey(VK_RETURN, 12);
            const auto kBsp = makeKey(VK_BACK, 14);
            const auto kShf = makeKey(VK_SHIFT, 15);
            const auto kCfm = makeKey(VK_RETURN, 4);
            m_model.keyguides.push_back({ kInp.first, kInp.second, lblInput, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kBsp.first, kBsp.second, lblBksp, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kShf.first, kShf.second,
                (!m_model.editingNumeric && !m_model.editingIsHexColor) ? lblShift : lblClear, OverlayAction::None, {} });
            m_model.keyguides.push_back({ kCfm.first, kCfm.second, lblConfirm, OverlayAction::SaveSettings, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        } else if (m_model.editingMultiline) {
            const auto kSav = makeKey(VK_RETURN, 4);
            const auto kNewLine = makeKey(VK_RETURN, 14);
            m_model.keyguides.push_back({ kNewLine.first, kNewLine.second, lblNewline, OverlayAction::Activate, {} });
            m_model.keyguides.push_back({ kSav.first, kSav.second, lblSave, OverlayAction::SaveSettings, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        } else {
            const auto kSel = makeKey(VK_RETURN, 14);
            m_model.keyguides.push_back({ kSel.first, kSel.second, lblConfirm, OverlayAction::Activate, {} });
            m_model.keyguides.push_back({ kBck.first, kBck.second, lblCancel, OverlayAction::BackOrClose, {} });
        }
    } else if (m_model.fileBrowser.active) {
        // 全屏文件浏览器按键提示：上级目录、打开/选中、确认、返回
        // Full-screen file browser keyguides: parent directory, open/select, confirm, back
        const auto kUp  = makeKey('A', 2);
        const auto kOpn = makeKey('F', 14);
        const auto kSav = makeKey(VK_SPACE, 4);
        const auto kBck = makeKey(VK_ESCAPE, 13);
        const std::wstring lblParent = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_parent_dir", "Parent"));
        m_model.keyguides.push_back({ kUp.first, kUp.second, lblParent, OverlayAction::NavLeft, {} });
        m_model.keyguides.push_back({ kOpn.first, kOpn.second, lblSelect, OverlayAction::Activate, {} });
        m_model.keyguides.push_back({ kSav.first, kSav.second, lblConfirm, OverlayAction::SaveSettings, {} });
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    } else if (ModRegistry::Instance().GetActiveCustomPage().active) {
        // 第三层页面始终常驻显示返回/ESC 按键提示与操作引导
        // Third-level page always displays the Back/ESC keyguide persistently
        const auto kBck = makeKey(VK_ESCAPE, 13);
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    } else if (!m_model.inDetail) {
        // 一级模组列表：选择 = F / X，搜索 = V / RS，关闭 = Esc / B
        // Level 1 mod list: Select = F / X, Search = V / RS, Close = Esc / B
        const auto kSel = makeKey('F', 14);
        const auto kSch = makeKey('V', 7);
        const auto kCls = makeKey(VK_ESCAPE, 13);
        const std::wstring lblSearch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_search", "Search"));
        m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
        m_model.keyguides.push_back({ kSch.first, kSch.second, lblSearch, OverlayAction::Search, {} });
        m_model.keyguides.push_back({ kCls.first, kCls.second, lblClose, OverlayAction::BackOrClose, {} });
    } else {
        // [GameHTML] settingsview.html：动态显示当前焦点控件专属操作提示 + 搜索 (V / RS) + 恢复 (R / Y) + 保存 (Space / Start) + 返回 (Esc / B)
        // [GameHTML] settingsview.html: dynamically show focused-control hint + Search (V / RS) + Restore (R / Y) + Save (Space / Start) + Back (Esc / B)
        const auto kRes = makeKey('R', 15);
        const auto kSel = makeKey('F', 14);
        const auto kSch = makeKey('V', 7);
        const auto kSav = makeKey(VK_SPACE, 4);
        const auto kBck = makeKey(VK_ESCAPE, 13);
        const SpriteInfo lrSp = GetSpriteInfo(pad ? SpriteId::Pad_Dpad_LeftRight : SpriteId::Key_A_D);

        const std::wstring lblSearch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_search", "Search"));
        const std::wstring lblAdjust = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_adjust", "Adjust"));
        const std::wstring lblEdit   = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_edit", "Edit"));
        const std::wstring lblBrowse = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_browse", "Browse"));
        const std::wstring lblExpand = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_expand", "Expand"));
        const std::wstring lblRecord = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_record", "Record"));
        const std::wstring lblSwitch = Utf8ToWide(I18nManager::Instance().GetText("cmm_key_switch_thumb", "Min/Max"));

        if (m_model.selectedRowIndex < m_model.rows.size()) {
            const auto& row = m_model.rows[m_model.selectedRowIndex];
            switch (row.kind) {
                case RowKind::ReorderItem:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblReorder, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblToggle, OverlayAction::Activate, {} });
                    break;
                case RowKind::Toggle:
                case RowKind::Dropdown:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblAdjust, OverlayAction::None, {} });
                    break;
                case RowKind::Slider:
                case RowKind::ColorChannel:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblAdjust, OverlayAction::None, {} });
                    break;
                case RowKind::Number:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblEdit, OverlayAction::Activate, {} });
                    break;
                case RowKind::RangeSlider:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSwitch, OverlayAction::Activate, {} });
                    break;
                case RowKind::Date:
                case RowKind::Time:
                    m_model.keyguides.push_back({ lrSp.atlas, lrSp.rect, lblAdjust, OverlayAction::None, {} });
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                case RowKind::Section:
                case RowKind::ColorHeader:
                case RowKind::MultiSelectHeader:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblExpand, OverlayAction::Activate, {} });
                    break;
                case RowKind::MultiSelectOption:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblToggle, OverlayAction::Activate, {} });
                    break;
                case RowKind::Text:
                case RowKind::ColorHex:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblEdit, OverlayAction::Activate, {} });
                    break;
                case RowKind::Keybind:
                case RowKind::GamepadBind:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblRecord, OverlayAction::Activate, {} });
                    break;
                case RowKind::FilePath:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblBrowse, OverlayAction::Activate, {} });
                    break;
                case RowKind::Button:
                case RowKind::EmptyRow:
                    m_model.keyguides.push_back({ kSel.first, kSel.second, lblSelect, OverlayAction::Activate, {} });
                    break;
                default:
                    break;
            }
        }
        m_model.keyguides.push_back({ kSch.first, kSch.second, lblSearch, OverlayAction::Search, {} });
        m_model.keyguides.push_back({ kRes.first, kRes.second, lblRestore, OverlayAction::ResetDefault, {} });
        m_model.keyguides.push_back({ kSav.first, kSav.second, lblSave, OverlayAction::SaveSettings, {} });
        m_model.keyguides.push_back({ kBck.first, kBck.second, lblBack, OverlayAction::BackOrClose, {} });
    }

    float curRight = vp.KeyguideRight();
    const float barY = vp.KeyguideY();
    // 从右向左排列提示项：宽度 = 内边距 + 图标 + 间隔 + 文本宽
    // Lay out keyguide items right-to-left: width = padding + icon + gap + text width
    for (auto it = m_model.keyguides.rbegin(); it != m_model.keyguides.rend(); ++it) {
        const float srcW = std::max(1.0f, it->iconSrc.right - it->iconSrc.left);
        const float srcH = std::max(1.0f, it->iconSrc.bottom - it->iconSrc.top);
        float iconW = 0.0f;
        float iconH = 0.0f;
        Layout::ComputeKeyguideIconSize(srcW, srcH, iconW, iconH);
        const float textW = std::max(36.0f, m_theme.MeasureTextWidth(it->label, m_theme.FormatKeyguide(), 260.0f));
        const float itemW = 12.0f + iconW + 8.0f + textW + 18.0f;
        it->bounds = D2D1::RectF(curRight - itemW, barY, curRight, barY + Layout::kKeyguideBarH);
        curRight -= itemW;
    }
}

// 处理一帧的全部输入：优先消费按键录制与文本编辑，再分发动作、滚轮与鼠标点击/拖拽；返回 false 表示请求关闭菜单
// Process one frame of input: consume keybind capture and text editing first, then dispatch actions, wheel and mouse clicks/drags; returns false to request closing the menu
bool UiController::ProcessInputs(const ViewportMetrics& vp, const std::vector<OverlayAction>& actions,
                                 const MouseState& mouse, const std::string& langCode) {
    if (m_model.capturingRowIndex != SIZE_MAX) {
        // 优先响应底部按键提示按钮点击（清除/取消）
        // Prioritize bottom keyguide button clicks while capturing (Clear/Cancel)
        if (mouse.valid && (mouse.leftClicked || mouse.rightClicked)) {
            for (const auto& kg : m_model.keyguides) {
                const bool hit = (mouse.x >= kg.bounds.left - 4.0f && mouse.x <= kg.bounds.right + 4.0f &&
                                  mouse.y >= kg.bounds.top - 8.0f && mouse.y <= kg.bounds.bottom + 12.0f);
                if (hit) {
                    if (kg.action == OverlayAction::BackOrClose) {
                        OverlayInput::Instance().CancelKeybindCapture();
                        m_model.capturingRowIndex = SIZE_MAX;
                        return true;
                    }
                    if (kg.action == OverlayAction::ResetDefault) {
                        if (m_model.capturingRowIndex < m_model.rows.size()) {
                            const auto& row = m_model.rows[m_model.capturingRowIndex];
                            ModRegistry::Instance().SetItemTextValue(
                                row.mod_index, row.tab_index, row.sec_index, row.item_index, "");
                            AutoSaveActiveMod();
                        }
                        OverlayInput::Instance().CancelKeybindCapture();
                        m_model.capturingRowIndex = SIZE_MAX;
                        return true;
                    }
                }
            }

            // 若点击在当前录制项的控制框内，则录制为鼠标左键或右键绑定
            // If clicked within the control bounds of the capturing row, record as mouse Left/Right binding
            if (m_model.capturingRowIndex < m_model.rows.size()) {
                const auto& row = m_model.rows[m_model.capturingRowIndex];
                if (PointInRect(mouse.x, mouse.y, row.controlBounds)) {
                    unsigned mod = 0;
                    if ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) mod |= 1;
                    if ((::GetAsyncKeyState(VK_MENU) & 0x8000) != 0)    mod |= 2;
                    if ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0)   mod |= 4;
                    crimson::Binding b{};
                    b.gamepad = false;
                    b.modifiers = mod;
                    b.code = mouse.rightClicked ? VK_RBUTTON : VK_LBUTTON;
                    ModRegistry::Instance().SetItemTextValue(
                        row.mod_index, row.tab_index, row.sec_index, row.item_index, crimson::SerializeBinding(b));
                    AutoSaveActiveMod();
                    OverlayInput::Instance().CancelKeybindCapture();
                    m_model.capturingRowIndex = SIZE_MAX;
                    return true;
                }
            }

            // 点击外部且未命中按键提示栏：右键取消录制，左键点击外部亦取消
            // Clicked outside without hitting keyguides: right-click cancels, left-click outside also cancels
            OverlayInput::Instance().CancelKeybindCapture();
            m_model.capturingRowIndex = SIZE_MAX;
            return true;
        }
        // 录制热键中：完成或取消时把录制结果写回设置项
        // While capturing a keybind: write the captured binding back to the setting when completed or cancelled
        const auto res = OverlayInput::Instance().ConsumeKeybindCaptureResult();
        if (res.completed || res.cancelled) {
            if (res.completed && m_model.capturingRowIndex < m_model.rows.size()) {
                const auto& row = m_model.rows[m_model.capturingRowIndex];
                ModRegistry::Instance().SetItemTextValue(
                    row.mod_index, row.tab_index, row.sec_index, row.item_index, res.bindingStr);
                AutoSaveActiveMod();
            }
            m_model.capturingRowIndex = SIZE_MAX;
        }
        return true;
    }

    if (m_model.isEditingText) {
        ProcessTextEditInput(vp, actions, mouse);
        return true;
    }

    // 优先处理通用确认弹窗（按钮确认 / 文件覆盖确认），层级高于文件浏览器与主页面
    // Prioritize generic confirm modal (button confirm / file overwrite), layered above file browser and main page
    if (m_model.confirmModal.active) {
        for (OverlayAction act : actions) {
            switch (act) {
                case OverlayAction::NavLeft:
                case OverlayAction::NavRight:
                    m_model.confirmModal.selectedButton = 1 - m_model.confirmModal.selectedButton;
                    break;
                case OverlayAction::Activate:
                    ExecuteConfirmModalChoice(m_model.confirmModal.selectedButton);
                    return true;
                case OverlayAction::BackOrClose:
                case OverlayAction::ToggleOpen:
                    ExecuteConfirmModalChoice(1);
                    return true;
                default:
                    break;
            }
        }
        if (mouse.valid) {
            for (int i = 0; i < 2; ++i) {
                if (PointInRect(mouse.x, mouse.y, m_model.confirmModal.buttonBounds[i])) {
                    m_model.confirmModal.selectedButton = i;
                    if (mouse.leftClicked) {
                        ExecuteConfirmModalChoice(i);
                        return true;
                    }
                }
            }
        }
        if (mouse.rightClicked) {
            ExecuteConfirmModalChoice(1);
        }
        return true;
    }

    // 处理游戏设置风格全屏文件浏览器输入（支持与主设置页一致的悬停跟随、平滑滚轮、拖拽滚动条与 Q/E/箭头切换盘符）
    // Handle full-screen file browser inputs (matches main settings list: hover-follows-focus, smooth wheel, draggable scrollbar and drive switching)
    if (m_model.fileBrowser.active) {
        auto& fb = m_model.fileBrowser;
        const float itemStride = Layout::kRowHeight + Layout::kRowGap;
        const float listH = std::max(40.0f, fb.listBounds.bottom - fb.listBounds.top);
        const float totalH = static_cast<float>(fb.entries.size()) * itemStride;
        const float maxFbScroll = std::max(0.0f, totalH - listH);

        auto scrollFbIntoView = [&]() {
            const float top = static_cast<float>(fb.selectedEntry) * itemStride;
            const float bot = top + Layout::kRowHeight;
            if (top - itemStride < fb.targetScrollOffset) fb.targetScrollOffset = std::max(0.0f, top - itemStride);
            else if (bot + itemStride > fb.targetScrollOffset + listH) fb.targetScrollOffset = std::min(maxFbScroll, bot + itemStride - listH);
        };
        auto switchDrive = [&](int delta) {
            if (fb.drives.empty()) return;
            fb.currentDriveIndex = (fb.currentDriveIndex + fb.drives.size() + static_cast<std::size_t>(delta)) % fb.drives.size();
            fb.currentDir = fb.drives[fb.currentDriveIndex] + "\\";
            RefreshFileBrowserEntries();
        };
        auto goParentDir = [&]() {
            std::filesystem::path p(Utf8ToWide(fb.currentDir));
            if (p.has_parent_path() && p.parent_path() != p) {
                fb.currentDir = WideToUtf8(p.parent_path().c_str());
                RefreshFileBrowserEntries();
            }
        };
        auto activateEntry = [&](std::size_t idx) {
            if (idx >= fb.entries.size()) return;
            const auto entry = fb.entries[idx];
            if (entry.is_dir) {
                fb.currentDir = entry.full_path_utf8;
                RefreshFileBrowserEntries();
            } else {
                fb.fileNameBuffer = entry.name_utf8;
                CommitFileBrowserSelection();
            }
        };

        for (OverlayAction act : actions) {
            switch (act) {
                case OverlayAction::BackOrClose:
                case OverlayAction::ToggleOpen:
                    fb.active = false;
                    return true;
                case OverlayAction::NavUp:
                    if (fb.selectedEntry > 0) --fb.selectedEntry;
                    scrollFbIntoView();
                    break;
                case OverlayAction::NavDown:
                    if (fb.selectedEntry + 1 < fb.entries.size()) ++fb.selectedEntry;
                    scrollFbIntoView();
                    break;
                case OverlayAction::NavLeft:
                    goParentDir();
                    break;
                case OverlayAction::PrevTab:
                    switchDrive(-1);
                    break;
                case OverlayAction::NextTab:
                    switchDrive(1);
                    break;
                case OverlayAction::Activate:
                    if (fb.selectedEntry < fb.entries.size()) {
                        activateEntry(fb.selectedEntry);
                    } else {
                        CommitFileBrowserSelection();
                    }
                    return true;
                case OverlayAction::SaveSettings:
                    CommitFileBrowserSelection();
                    return true;
                default:
                    break;
            }
        }
        if (mouse.valid) {
            if (mouse.leftReleased || !mouse.leftDown) {
                fb.isDraggingScrollbar = false;
            }
            if (fb.isDraggingScrollbar && mouse.leftDown) {
                const float thumbH = fb.scrollbarThumbBounds.bottom - fb.scrollbarThumbBounds.top;
                const float travel = std::max(1.0f, listH - thumbH);
                const float dy = mouse.y - fb.scrollbarDragAnchorY;
                fb.targetScrollOffset = std::clamp(fb.scrollbarDragStartOffset + (dy / travel) * maxFbScroll, 0.0f, maxFbScroll);
                fb.scrollOffset = fb.targetScrollOffset;
                return true;
            }
            if (std::fabs(mouse.wheelDelta) > 0.01f) {
                fb.targetScrollOffset = std::clamp(fb.targetScrollOffset - mouse.wheelDelta * itemStride * 2.0f, 0.0f, maxFbScroll);
            }
            if (mouse.moved && !fb.isDraggingScrollbar && PointInRect(mouse.x, mouse.y, fb.listBounds)) {
                for (std::size_t i = 0; i < fb.entries.size(); ++i) {
                    if (PointInRect(mouse.x, mouse.y, fb.entries[i].bounds)) {
                        fb.selectedEntry = i;
                        break;
                    }
                }
            }
            if (mouse.rightClicked) {
                fb.active = false;
                return true;
            }
            if (mouse.leftClicked) {
                if (fb.scrollbarTrackBounds.right > fb.scrollbarTrackBounds.left && PointInRect(mouse.x, mouse.y, fb.scrollbarTrackBounds)) {
                    fb.isDraggingScrollbar = true;
                    fb.scrollbarDragAnchorY = mouse.y;
                    fb.scrollbarDragStartOffset = fb.scrollOffset;
                    if (!PointInRect(mouse.x, mouse.y, fb.scrollbarThumbBounds)) {
                        const float ratio = std::clamp((mouse.y - fb.listBounds.top) / listH, 0.0f, 1.0f);
                        fb.targetScrollOffset = ratio * maxFbScroll;
                        fb.scrollbarDragStartOffset = fb.targetScrollOffset;
                    }
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, fb.driveLeftBounds)) { switchDrive(-1); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.driveRightBounds)) { switchDrive(1); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.upBtnBounds)) { goParentDir(); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.confirmBtnBounds)) { CommitFileBrowserSelection(); return true; }
                if (PointInRect(mouse.x, mouse.y, fb.cancelBtnBounds)) { fb.active = false; return true; }
                for (const auto& kg : m_model.keyguides) {
                    if (PointInRect(mouse.x, mouse.y, kg.bounds)) {
                        if (kg.action == OverlayAction::BackOrClose) { fb.active = false; return true; }
                        if (kg.action == OverlayAction::SaveSettings) { CommitFileBrowserSelection(); return true; }
                        if (kg.action == OverlayAction::NavLeft) { goParentDir(); return true; }
                        if (kg.action == OverlayAction::Activate) { activateEntry(fb.selectedEntry); return true; }
                    }
                }
                if (fb.fileNameBounds.right > fb.fileNameBounds.left && PointInRect(mouse.x, mouse.y, fb.fileNameBounds)) {
                    fb.editingFileName = true;
                    m_model.isEditingText = true;
                    m_model.editingMultiline = false;
                    m_model.editingNumeric = false;
                    m_model.editingIsHexColor = false;
                    m_model.editingRowIndex = SIZE_MAX;
                    m_model.editingBuffer = fb.fileNameBuffer;
                    m_model.editingCaret = m_model.editingBuffer.size();
                    m_model.editingSelAnchor = m_model.editingCaret;
                    m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                                     HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
                    OverlayInput::Instance().SetTextEditing(true, false);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, fb.listBounds)) {
                    for (std::size_t i = 0; i < fb.entries.size(); ++i) {
                        if (PointInRect(mouse.x, mouse.y, fb.entries[i].bounds)) {
                            if (fb.entries[i].is_dir) {
                                activateEntry(i);
                            } else if (fb.selectedEntry == i && fb.fileNameBuffer == fb.entries[i].name_utf8) {
                                activateEntry(i);
                            } else {
                                fb.selectedEntry = i;
                                fb.fileNameBuffer = fb.entries[i].name_utf8;
                            }
                            return true;
                        }
                    }
                }
            }
        }
        return true;
    }

    // 优先处理保存确认模态弹窗输入（屏蔽底层一切交互；支持左右选按钮、确认键以及各按钮直达快捷键）
    // Prioritize save-prompt modal inputs (blocks all underlying interactions; supports L/R focus, Activate, and direct button hotkeys)
    if (m_model.savePrompt.active) {
        for (OverlayAction act : actions) {
            switch (act) {
                case OverlayAction::NavLeft:
                    m_model.savePrompt.selectedButton = (m_model.savePrompt.selectedButton + 2) % 3;
                    break;
                case OverlayAction::NavRight:
                    m_model.savePrompt.selectedButton = (m_model.savePrompt.selectedButton + 1) % 3;
                    break;
                case OverlayAction::SaveSettings:
                    // 直达快捷键（Tab / 手柄 Start）：保存并离开
                    // Direct hotkey (Tab / pad Start): save and leave
                    return ExecuteSavePromptChoice(0);
                case OverlayAction::ResetDefault:
                    // 直达快捷键（R / 手柄 Y）：不保存并离开
                    // Direct hotkey (R / pad Y): discard and leave
                    return ExecuteSavePromptChoice(1);
                case OverlayAction::BackOrClose:
                case OverlayAction::ToggleOpen:
                    // 直达快捷键（Esc / 手柄 B / 菜单开关热键）：取消弹窗并停留在当前页
                    // Direct hotkey (Esc / pad B / menu toggle): cancel modal and stay on current page
                    return ExecuteSavePromptChoice(2);
                case OverlayAction::Activate:
                    return ExecuteSavePromptChoice(m_model.savePrompt.selectedButton);
                default:
                    break;
            }
        }
        if (mouse.valid) {
            for (int i = 0; i < 3; ++i) {
                if (PointInRect(mouse.x, mouse.y, m_model.savePrompt.buttonBounds[i])) {
                    m_model.savePrompt.selectedButton = i;
                    if (mouse.leftClicked) {
                        return ExecuteSavePromptChoice(i);
                    }
                }
            }
        }
        if (mouse.rightClicked) {
            return ExecuteSavePromptChoice(2);
        }
        return true;
    }

    // 第三层完全自绘页面输入转发：处理返回/关闭或将输入事件派发给 Mod
    // Forward inputs to the third-level custom page: handle Back/close or dispatch input events to the mod
    if (ModRegistry::Instance().GetActiveCustomPage().active) {
        for (OverlayAction act : actions) {
            if (act == OverlayAction::BackOrClose) {
                ModRegistry::Instance().CloseCustomPage();
                return true;
            }
            if (act == OverlayAction::ToggleOpen) {
                // 收到菜单开关动作时，关闭自绘页面并请求关闭主菜单
                // On menu toggle action, close custom page and request closing the main menu
                ModRegistry::Instance().CloseCustomPage();
                return false;
            }
            CrimsonCustomInputEvent ev{};
            ev.kind = CRIMSON_INPUT_ACTION;
            switch (act) {
                case OverlayAction::NavUp: ev.action = CRIMSON_NAV_UP; break;
                case OverlayAction::NavDown: ev.action = CRIMSON_NAV_DOWN; break;
                case OverlayAction::NavLeft: ev.action = CRIMSON_NAV_LEFT; break;
                case OverlayAction::NavRight: ev.action = CRIMSON_NAV_RIGHT; break;
                case OverlayAction::Activate: ev.action = CRIMSON_NAV_ACTIVATE; break;
                case OverlayAction::ResetDefault: ev.action = CRIMSON_NAV_RESET; break;
                case OverlayAction::SaveSettings: ev.action = CRIMSON_NAV_SAVE; break;
                case OverlayAction::PrevTab: ev.action = CRIMSON_NAV_PREV_TAB; break;
                case OverlayAction::NextTab: ev.action = CRIMSON_NAV_NEXT_TAB; break;
                default: break;
            }
            if (ev.action != CRIMSON_NAV_NONE) {
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
        }
        if (mouse.valid) {
            if (mouse.leftClicked) {
                // 点击底部常驻返回提示直接退出第三层页面
                // Clicking the persistent bottom Back keyguide exits the third-level page
                for (const auto& kg : m_model.keyguides) {
                    if (kg.action == OverlayAction::BackOrClose && PointInRect(mouse.x, mouse.y, kg.bounds)) {
                        ModRegistry::Instance().CloseCustomPage();
                        return true;
                    }
                }
            }
            if (mouse.rightClicked) {
                ModRegistry::Instance().CloseCustomPage();
                return true;
            }
            CrimsonCustomInputEvent ev{};
            ev.mouse_x = mouse.x;
            ev.mouse_y = mouse.y;
            if (mouse.moved) {
                ev.kind = CRIMSON_INPUT_MOUSE_MOVE;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
            if (mouse.leftClicked) {
                ev.kind = CRIMSON_INPUT_MOUSE_DOWN;
                ev.mouse_button = 0;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
            if (std::fabs(mouse.wheelDelta) > 0.01f) {
                ev.kind = CRIMSON_INPUT_MOUSE_WHEEL;
                ev.wheel_delta = mouse.wheelDelta;
                ModRegistry::Instance().DispatchCustomPageInput(ev);
            }
        }
        return true;
    }

    for (OverlayAction act : actions) {
        switch (act) {
            case OverlayAction::ToggleOpen:
                // 开关热键（默认 F5）：打开后 200ms 内忽略残余关闭请求，防止连按抖动
                // Toggle hotkey (default F5): ignore residual close within 200ms after opening to prevent rapid-toggle bounce
                if (GetTickCount64() - m_model.openAnimStartTick < 200ull) {
                    return true;
                }
                return RequestCloseMenu();

            case OverlayAction::BackOrClose:
                if (!m_model.search.query.empty()) {
                    // 若存在搜索过滤词，按 Esc 优先清除搜索恢复完整列表
                    // When a search filter is active, Esc clears the search first to restore the full list
                    m_model.search.query.clear();
                    return true;
                }
                if (m_model.inDetail) {
                    ReturnToModList();
                    return true;
                }
                return false;

            case OverlayAction::Search:
                // 打开居中弹窗式设置搜索
                // Open centered spotlight-style settings search modal
                OpenSearchModal();
                return true;

            case OverlayAction::NavUp:
                if (m_model.selectedRowIndex < m_model.rows.size() &&
                    m_model.rows[m_model.selectedRowIndex].kind == RowKind::LongText) {
                    float rowTop = 0.0f;
                    for (std::size_t k = 0; k < m_model.selectedRowIndex; ++k) {
                        rowTop += m_model.rows[k].row_height + Layout::kRowGap;
                    }
                    const float kMargin = Layout::kRowHeight + Layout::kRowGap;
                    if (m_model.targetScrollOffset > rowTop - kMargin + 10.0f) {
                        // 长文本内部平滑向上滚动一行高度
                        // Smoothly scroll up by one row height within long text
                        m_model.targetScrollOffset = std::max(0.0f, m_model.targetScrollOffset - (Layout::kRowHeight + Layout::kRowGap));
                        break;
                    }
                }
                if (m_model.selectedRowIndex > 0) {
                    --m_model.selectedRowIndex;
                    m_model.EnsureValidFocus(-1);
                    m_model.ScrollFocusIntoView();
                } else if (m_model.targetScrollOffset > 0.0f) {
                    m_model.targetScrollOffset = std::max(0.0f, m_model.targetScrollOffset - (Layout::kRowHeight + Layout::kRowGap));
                }
                break;

            case OverlayAction::NavDown:
                if (m_model.selectedRowIndex < m_model.rows.size() &&
                    m_model.rows[m_model.selectedRowIndex].kind == RowKind::LongText) {
                    float rowTop = 0.0f;
                    for (std::size_t k = 0; k < m_model.selectedRowIndex; ++k) {
                        rowTop += m_model.rows[k].row_height + Layout::kRowGap;
                    }
                    const float rowBottom = rowTop + m_model.rows[m_model.selectedRowIndex].row_height;
                    const float listH = std::max(100.0f, m_model.visibleListHeight);
                    const float kMargin = Layout::kRowHeight + Layout::kRowGap;
                    if (m_model.targetScrollOffset + listH < rowBottom + kMargin - 10.0f) {
                        // 长文本内部平滑向下滚动一行高度
                        // Smoothly scroll down by one row height within long text
                        const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listH);
                        m_model.targetScrollOffset = std::min(maxScroll, m_model.targetScrollOffset + (Layout::kRowHeight + Layout::kRowGap));
                        break;
                    }
                }
                if (m_model.selectedRowIndex + 1 < m_model.rows.size()) {
                    ++m_model.selectedRowIndex;
                    m_model.EnsureValidFocus(1);
                    m_model.ScrollFocusIntoView();
                } else {
                    const float listH = std::max(100.0f, m_model.visibleListHeight);
                    const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listH);
                    if (m_model.targetScrollOffset < maxScroll) {
                        m_model.targetScrollOffset = std::min(maxScroll, m_model.targetScrollOffset + (Layout::kRowHeight + Layout::kRowGap));
                    }
                }
                break;

            case OverlayAction::NavLeft:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], -1);
                }
                break;

            case OverlayAction::NavRight:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    AdjustRowValue(m_model.rows[m_model.selectedRowIndex], 1);
                }
                break;

            case OverlayAction::Activate:
                if (m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex]);
                }
                break;

            case OverlayAction::PrevTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::NextTab:
                if (m_model.inDetail && m_model.tabs.size() > 1u) {
                    m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                }
                break;

            case OverlayAction::ResetDefault:
                ResetCurrentPageDefaults(langCode);
                break;

            case OverlayAction::SaveSettings:
                SaveCurrentMod(langCode);
                break;

            default:
                break;
        }
    }

    if (mouse.rightClicked) {
        if (m_model.inDetail) {
            ReturnToModList();
            return true;
        }
        return false;
    }

    const float listHeight = vp.ListHeight();
    // 鼠标滚轮：普通浏览态始终平滑滚动主列表，未激活控件绝不拦截滚轮避免滚动滞涩
    // Mouse wheel: always smoothly scrolls the main list while browsing; unactivated controls never hijack the wheel
    if (std::fabs(mouse.wheelDelta) > 0.01f) {
        const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
        m_model.targetScrollOffset = std::clamp(
            m_model.targetScrollOffset - mouse.wheelDelta * (Layout::kRowHeight + Layout::kRowGap) * 2.0f,
            0.0f, maxScroll);
    }

    // 鼠标悬停时同步选中行（拖拽滑块/滚动条期间跳过）
    // Hovering a row selects it (skipped while dragging the slider or scrollbar)
    if (mouse.moved && !m_model.isDraggingSlider && !m_model.isDraggingScrollbar) {
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            if (m_model.rows[i].IsFocusable() && PointInRect(mouse.x, mouse.y, m_model.rows[i].bounds)) {
                m_model.selectedRowIndex = i;
                break;
            }
        }
    }

    if (mouse.leftClicked) {
        if (m_model.inDetail && m_model.tabs.size() > 1u) {
            if (PointInRect(mouse.x, mouse.y, m_model.prevTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex == 0) ? (m_model.tabs.size() - 1) : (m_model.activeTabIndex - 1);
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            if (PointInRect(mouse.x, mouse.y, m_model.nextTabGuideBounds)) {
                m_model.activeTabIndex = (m_model.activeTabIndex + 1) % m_model.tabs.size();
                m_model.selectedRowIndex = 0;
                m_model.scrollOffset = 0.0f;
                m_model.targetScrollOffset = 0.0f;
                return true;
            }
            for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
                if (PointInRect(mouse.x, mouse.y, m_model.tabs[i].bounds)) {
                    m_model.activeTabIndex = i;
                    m_model.selectedRowIndex = 0;
                    m_model.scrollOffset = 0.0f;
                    m_model.targetScrollOffset = 0.0f;
                    return true;
                }
            }
        }
        if (PointInRect(mouse.x, mouse.y, m_model.scrollbarTrackBounds)) {
            m_model.isDraggingScrollbar = true;
            m_model.scrollbarDragAnchorY = mouse.y;
            m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            if (!PointInRect(mouse.x, mouse.y, m_model.scrollbarThumbBounds)) {
                const float ratio = std::clamp((mouse.y - vp.ListTop()) / listHeight, 0.0f, 1.0f);
                const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
                m_model.targetScrollOffset = ratio * maxScroll;
                m_model.scrollbarDragStartOffset = m_model.targetScrollOffset;
            }
            return true;
        }
        // 点击搜索栏或清空按钮
        // Click on the search bar or its clear button
        if (!m_model.search.query.empty() && PointInRect(mouse.x, mouse.y, m_model.search.clearBtnBounds)) {
            m_model.search.query.clear();
            return true;
        }
        if (PointInRect(mouse.x, mouse.y, m_model.search.barBounds)) {
            m_model.search.editing = true;
            m_model.isEditingText = true;
            m_model.editingMultiline = false;
            m_model.editingNumeric = false;
            m_model.editingIsHexColor = false;
            m_model.editingRowIndex = SIZE_MAX;
            m_model.editingBuffer = m_model.search.query;
            m_model.editingCaret = m_model.editingBuffer.size();
            m_model.editingSelAnchor = m_model.editingCaret;
            m_model.virtualKeyboard.active = (OverlayInput::Instance().GetActiveDevice() == InputDevice::Gamepad) ||
                                             HostConfigStore::Instance().GetSnapshot().force_gamepad_ui;
            OverlayInput::Instance().SetTextEditing(true, false);
            return true;
        }

        for (const auto& kg : m_model.keyguides) {
            if (PointInRect(mouse.x, mouse.y, kg.bounds)) {
                if (kg.action == OverlayAction::BackOrClose) {
                    if (m_model.inDetail) { ReturnToModList(); return true; }
                    return false;
                }
                if (kg.action == OverlayAction::ToggleOpen) {
                    return RequestCloseMenu();
                }
                if (kg.action == OverlayAction::ResetDefault) { ResetCurrentPageDefaults(langCode); return true; }
                if (kg.action == OverlayAction::SaveSettings) { SaveCurrentMod(langCode); return true; }
                if (kg.action == OverlayAction::Search) {
                    OpenSearchModal();
                    return true;
                }
                if (kg.action == OverlayAction::Activate && m_model.selectedRowIndex < m_model.rows.size()) {
                    ActivateRow(m_model.rows[m_model.selectedRowIndex]);
                    return true;
                }
            }
        }
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            auto& row = m_model.rows[i];
            if (!row.IsFocusable() || !PointInRect(mouse.x, mouse.y, row.bounds)) continue;
            m_model.selectedRowIndex = i;

            if (row.kind == RowKind::CustomRow) {
                // 自绘行鼠标点击：向 Mod 分发鼠标按下与确认输入动作
                // Custom row mouse click: dispatch mouse down and activation actions to the mod
                const std::string tabKey = (row.tab_index < m_model.tabs.size()) ? m_model.tabs[row.tab_index].tab_key : std::string();
                CrimsonCustomInputEvent ev{};
                ev.kind = CRIMSON_INPUT_MOUSE_DOWN;
                ev.action = CRIMSON_NAV_ACTIVATE;
                ev.mouse_x = mouse.x;
                ev.mouse_y = mouse.y;
                ev.mouse_button = 0;
                ModRegistry::Instance().DispatchCustomRowInput(row.mod_id, tabKey, row.item.key, ev);
                return true;
            }

            if (row.kind == RowKind::ReorderItem) {
                if (PointInRect(mouse.x, mouse.y, row.upArrowBounds)) {
                    AdjustRowValue(row, -1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.downArrowBounds)) {
                    AdjustRowValue(row, 1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.toggleBounds)) {
                    ActivateRow(row);
                    return true;
                }
            }

            if (row.kind == RowKind::Toggle || row.kind == RowKind::Slider || row.kind == RowKind::Number ||
                row.kind == RowKind::Dropdown || row.kind == RowKind::ColorChannel) {
                if (PointInRect(mouse.x, mouse.y, row.leftArrowBounds)) {
                    AdjustRowValue(row, -1);
                    return true;
                }
                if (PointInRect(mouse.x, mouse.y, row.rightArrowBounds)) {
                    AdjustRowValue(row, 1);
                    return true;
                }
            }
            // 点击日期/时间文字区域切换激活的 年月日 / 时分秒 段（无左右箭头，精确分段测距）
            // Clicking date/time text area switches active Y/M/D or H/M/S segment (no arrows, exact segment hit-test)
            if ((row.kind == RowKind::Date || row.kind == RowKind::Time) &&
                PointInRect(mouse.x, mouse.y, row.controlBounds)) {
                const bool isDate = (row.kind == RowKind::Date);
                const float totalW = isDate ? 116.0f : 88.0f;
                const float startX = row.controlBounds.left + (row.controlBounds.right - row.controlBounds.left - totalW) * 0.5f;
                const float sep0 = startX + (isDate ? 46.0f : 30.0f);
                const float sep1 = sep0 + (isDate ? 32.0f : 30.0f);
                std::uint8_t seg = 0;
                if (mouse.x < sep0) {
                    seg = 0;
                } else if (mouse.x < sep1) {
                    seg = 1;
                } else {
                    seg = 2;
                }
                m_model.activeSegment = seg;
                return true;
            }
            if (row.kind == RowKind::Slider || row.kind == RowKind::ColorChannel || row.kind == RowKind::RangeSlider) {
                // 滑块轨道上下各扩大 14px 作为点击热区
                // Expand the slider track hit area by 14px above and below
                D2D1_RECT_F hitTrack = row.sliderTrackBounds;
                hitTrack.top -= 14.0f;
                hitTrack.bottom += 14.0f;
                if (PointInRect(mouse.x, mouse.y, hitTrack)) {
                    if (row.kind == RowKind::RangeSlider) {
                        float lo = row.item.min_value;
                        float hi = row.item.max_value;
                        crimson::ParseRangeValue(row.item.current_value.str_val, lo, hi);
                        const float span = std::max(0.0001f, row.item.max_value - row.item.min_value);
                        const float trackW = std::max(1.0f, row.sliderTrackBounds.right - row.sliderTrackBounds.left);
                        const float x0 = row.sliderTrackBounds.left + ((lo - row.item.min_value) / span) * trackW;
                        const float x1 = row.sliderTrackBounds.left + ((hi - row.item.min_value) / span) * trackW;
                        m_model.draggedRangeThumb = (std::fabs(mouse.x - x0) <= std::fabs(mouse.x - x1)) ? 0u : 1u;
                        m_model.activeRangeThumb = m_model.draggedRangeThumb;
                    }
                    m_model.isDraggingSlider = true;
                    m_model.draggedRowIndex = i;
                    SetSliderFromMouseX(row, mouse.x);
                    return true;
                }
            }
            ActivateRow(row);
            return true;
        }
    }

    if (m_model.isDraggingSlider) {
        if (mouse.leftDown && m_model.draggedRowIndex < m_model.rows.size()) {
            SetSliderFromMouseX(m_model.rows[m_model.draggedRowIndex], mouse.x);
        }
        if (mouse.leftReleased || !mouse.leftDown) {
            m_model.isDraggingSlider = false;
            m_model.draggedRowIndex = SIZE_MAX;
        }
    }

    if (m_model.isDraggingScrollbar) {
        if (mouse.leftDown) {
            const float thumbH = std::max(44.0f, m_model.scrollbarThumbBounds.bottom - m_model.scrollbarThumbBounds.top);
            const float trackSpan = std::max(1.0f, listHeight - thumbH);
            const float maxScroll = std::max(0.0f, m_model.totalContentHeight - listHeight);
            // 拖动滚动条滑块：按拖动距离占轨道比例换算目标滚动偏移
            // Dragging the scrollbar thumb: convert the drag distance into a target scroll offset proportional to the track span
            const float dy = mouse.y - m_model.scrollbarDragAnchorY;
            m_model.targetScrollOffset = std::clamp(m_model.scrollbarDragStartOffset + (dy / trackSpan) * maxScroll, 0.0f, maxScroll);
        }
        if (mouse.leftReleased || !mouse.leftDown) {
            m_model.isDraggingScrollbar = false;
        }
    }

    return true;
}

// 渲染一帧：重建模型、计算布局、处理输入、更新动画计时，最后绘制背景/页签栏/列表/详情页/提示栏/光标
// Render one frame: rebuild the model, compute layout, process input, update animation timers, then draw backdrop/tabbar/list/details/keyguides/cursor
bool UiController::RenderFrame(ID2D1RenderTarget* dc, float screenWidth, float screenHeight,
                               const std::string& currentLanguage) {
    if (!dc || screenWidth <= 0.0f || screenHeight <= 0.0f) return true;

    m_theme.EnsureResources(dc, m_dwriteFactory, m_selfModule, currentLanguage);

    const ULONGLONG nowTick = GetTickCount64();
    if (m_model.openAnimStartTick == 0) m_model.openAnimStartTick = nowTick;
    // 打开/关闭透明度动画：160ms 内三次缓出（ease-out）的整体透明度淡入/淡出
    // Open/close opacity animation: 160ms cubic ease-out full-UI fade-in / fade-out
    // [GameSeq] cd_seq_ui_logoutview_all_appear.paseq：opacity 0->1 位于 60..959 time piece（1 piece = 1/3600s，约 270ms）；
    //           cd_seq_ui_logoutview_all_disappear.paseq：整体 359 piece（约 100ms）。
    // [GameSeq] cd_seq_ui_logoutview_all_appear.paseq: opacity 0->1 over pieces 60..959 (1 piece = 1/3600 s, ~270 ms);
    //           cd_seq_ui_logoutview_all_disappear.paseq: 359 pieces in total (~100 ms).
    constexpr float kFadeInMs = 270.0f;
    constexpr float kFadeOutMs = 110.0f;
    constexpr float kMaxFrameStepMs = 33.0f;
    const float frameStepMs = (m_model.fadeLastTick == 0)
        ? 0.0f
        : std::min(static_cast<float>(nowTick - m_model.fadeLastTick), kMaxFrameStepMs);
    m_model.fadeLastTick = nowTick;
    if (m_model.isClosing) {
        m_model.fadeProgress -= frameStepMs / kFadeOutMs;
        if (m_model.fadeProgress <= 0.0f) {
            m_model.fadeProgress = 0.0f;
            m_model.isClosing = false;
            return false;
        }
    } else {
        m_model.fadeProgress = std::min(1.0f, m_model.fadeProgress + frameStepMs / kFadeInMs);
    }
    // smoothstep 缓动：起止都平滑，避免三次缓出开头过陡造成的“闪一下”观感
    // smoothstep easing: smooth at both ends, avoiding the abrupt start of a cubic ease-out that reads as a flash
    const float fadeT = m_model.fadeProgress;
    const float openAlpha = fadeT * fadeT * (3.0f - 2.0f * fadeT);
    // [GameCSS] tabbar.css:131-143 @keyframes header-focus-light (1.5s: 0% 0.15 -> 50% 0.30 -> 100% 0.15) 页签光晕呼吸动画
    // [GameCSS] tabbar.css:131-143 @keyframes header-focus-light (1.5s: 0% 0.15 -> 50% 0.30 -> 100% 0.15) tab focus-light breathing pulse
    const float tabPhase = static_cast<float>(nowTick % 1500ull) / 1500.0f;
    const float tabLightPulse = 0.15f + 0.15f * 0.5f * (1.0f - std::cos(tabPhase * 6.2831853f));
    // 聚焦行内晕轻柔呼吸脉动（2.4s 周期，0.0 -> 1.0）
    // Subtle focused-row inner halo breath (2.4s cycle, 0.0 -> 1.0)
    const float focusPhase = static_cast<float>(nowTick % 2400ull) / 2400.0f;
    const float focusPulse = 0.5f * (1.0f - std::cos(focusPhase * 6.2831853f));

    float clientW = screenWidth;
    float clientH = screenHeight;
    if (HWND attached = OverlayInput::Instance().GetAttachedWindow(); attached && IsWindow(attached)) {
        RECT crc{};
        if (GetClientRect(attached, &crc) && (crc.right - crc.left) > 0 && (crc.bottom - crc.top) > 0) {
            clientW = static_cast<float>(crc.right - crc.left);
            clientH = static_cast<float>(crc.bottom - crc.top);
        }
    }
    const ViewportMetrics vp = ComputeViewportMetrics(screenWidth, screenHeight, clientW, clientH);

    const auto hostCfg = HostConfigStore::Instance().GetSnapshot();
    const InputDevice dev = hostCfg.force_gamepad_ui ? InputDevice::Gamepad : OverlayInput::Instance().GetActiveDevice();
    MouseState mouse = OverlayInput::Instance().GetMouseStateAndClearEvents();
    // 屏幕坐标转换到虚拟坐标系，供布局命中测试使用
    // Convert screen coordinates into the virtual coordinate space used by layout hit-testing
    MouseState virtualMouse = mouse;
    virtualMouse.x = vp.ScreenToVirtualX(mouse.x);
    virtualMouse.y = vp.ScreenToVirtualY(mouse.y);

    // 先重建模型并计算布局，使输入处理基于最新的行/页签包围盒
    // Rebuild the model and compute layout first so input handling uses up-to-date row/tab bounds
    m_model.Rebuild(currentLanguage);
    ComputeLayout(vp, dev, currentLanguage);

    if (!m_model.isClosing) {
        auto actions = OverlayInput::Instance().ConsumePendingActions();
        // 若鼠标点击落在虚拟手柄测试面板内，注入模拟手柄事件并消费本次鼠标点击避免穿透底层 UI
        // If the mouse click hits the virtual gamepad test panel, inject simulated gamepad actions and consume the click
        if (HandleVirtualGamepadClick(virtualMouse, actions)) {
            virtualMouse.leftClicked = false;
            virtualMouse.rightClicked = false;
        }
        // ProcessInputs 返回 false 表示请求关闭菜单：立即进入关闭淡出并继续绘制本帧，彻底消除 Clear 后跳帧导致的关闭闪烁
        // A false return from ProcessInputs requests closing: switch to close fade-out and keep drawing this frame so Clear() never flashes a blank frame
        if (!ProcessInputs(vp, actions, virtualMouse, currentLanguage)) {
            if (HostConfigStore::Instance().GetSnapshot().auto_save) {
                SaveAllModsSilent();
            }
            NotifyClosing();
        }

        // 输入可能改变了模型（选中行、页签等），重新构建并再次计算布局
        // Input may have changed the model (selection, tab, ...), so rebuild and recompute the layout again
        m_model.Rebuild(currentLanguage);
        ComputeLayout(vp, dev, currentLanguage);
    }

    // [GameCSS] itemlist.css @keyframes focus-list-item-line (0.05s: 0%->66% opacity 0->1) 选中行聚焦线淡入
    // [GameCSS] itemlist.css @keyframes focus-list-item-line (0.05s: 0%->66% opacity 0->1) selected-row focus line fades in
    if (m_model.animLastSelectedRow != m_model.selectedRowIndex) {
        m_model.animLastSelectedRow = m_model.selectedRowIndex;
        m_model.focusAnimStartTick = nowTick;
    }
    const float focusLineT = (m_model.focusAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.focusAnimStartTick) / 50.0f, 0.0f, 1.0f)
        : 1.0f;
    // 在动画前 66% 的时间内把聚焦线线性淡入到不透明
    // Fade the focus line in linearly over the first 66% of the animation
    const float focusLineAlpha = std::clamp(focusLineT / 0.66f, 0.0f, 1.0f);

    std::size_t curHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.rows.size(); ++i) {
            if (m_model.rows[i].IsFocusable() && PointInRect(virtualMouse.x, virtualMouse.y, m_model.rows[i].bounds)) {
                curHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredRow != curHover) {
        m_model.animLastHoveredRow = curHover;
        m_model.hoverAnimStartTick = nowTick;
    }
    if (curHover != SIZE_MAX && curHover < m_model.rows.size() && m_model.rows[curHover].kind == RowKind::CustomRow && virtualMouse.moved) {
        // 鼠标在自绘行上方移动：实时向模组分发坐标与移动事件
        // Mouse moved over custom row: dispatch coordinates and move event to the mod in real time
        const auto& crRow = m_model.rows[curHover];
        const std::string tabKey = (crRow.tab_index < m_model.tabs.size()) ? m_model.tabs[crRow.tab_index].tab_key : std::string();
        CrimsonCustomInputEvent ev{};
        ev.kind = CRIMSON_INPUT_MOUSE_MOVE;
        ev.mouse_x = virtualMouse.x;
        ev.mouse_y = virtualMouse.y;
        ModRegistry::Instance().DispatchCustomRowInput(crRow.mod_id, tabKey, crRow.item.key, ev);
    }
    const float hoverAlpha = (curHover != SIZE_MAX && m_model.hoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.hoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    if (m_model.animLastActiveTab != m_model.activeTabIndex) {
        m_model.animLastActiveTab = m_model.activeTabIndex;
        m_model.tabAnimStartTick = nowTick;
    }
    const float tabInProgress = (m_model.tabAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabAnimStartTick) / 200.0f, 0.0f, 1.0f)
        : 1.0f;

    std::size_t curTabHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.tabs.size(); ++i) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.tabs[i].bounds)) {
                curTabHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredTab != curTabHover) {
        m_model.animLastHoveredTab = curTabHover;
        m_model.tabHoverAnimStartTick = nowTick;
    }
    const float tabHoverAlpha = (curTabHover != SIZE_MAX && m_model.tabHoverAnimStartTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.tabHoverAnimStartTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    std::size_t curKgHover = SIZE_MAX;
    if (virtualMouse.valid) {
        for (std::size_t i = 0; i < m_model.keyguides.size(); ++i) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.keyguides[i].bounds)) {
                curKgHover = i;
                break;
            }
        }
    }
    if (m_model.animLastHoveredKeyguide != curKgHover) {
        m_model.animLastHoveredKeyguide = curKgHover;
        m_model.keyguideHoverAnimTick = nowTick;
    }
    const float keyguideHoverAlpha = (curKgHover != SIZE_MAX && m_model.keyguideHoverAnimTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.keyguideHoverAnimTick) / 150.0f, 0.0f, 1.0f)
        : 1.0f;

    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq (_opacity 0 -> 1)：按独立位掩码追踪每个弹窗的淡入动画，避免多弹窗叠加关闭时底层弹窗重新淡入闪烁
    // [GameSeq] cd_seq_ui_modalmessage_appear.paseq (_opacity 0 -> 1): track each modal via independent bitmask so closing a top modal never re-fades/flickers underlying modals
    std::uint32_t modalMask = 0;
    if (m_model.savePrompt.active) modalMask |= (1u << 1);
    if (m_model.confirmModal.active) modalMask |= (1u << 2);
    if (m_model.search.active) modalMask |= (1u << 3);
    if (m_model.multilineModal.active && m_model.isEditingText) modalMask |= (1u << 4);
    if (m_model.fileBrowser.active) modalMask |= (1u << 5);

    for (int id = 1; id <= 5; ++id) {
        const std::uint32_t bit = (1u << id);
        if ((modalMask & bit) && !(m_model.animModalPrevMask & bit)) {
            m_model.animModalStartTicks[id] = nowTick;
        } else if (!(modalMask & bit)) {
            m_model.animModalStartTicks[id] = 0;
        }
    }
    m_model.animModalPrevMask = modalMask;

    auto getModalAlpha = [&](int id) -> float {
        const ULONGLONG st = (id >= 1 && id <= 5) ? m_model.animModalStartTicks[id] : 0;
        if (st == 0) return 1.0f;
        const float t = std::clamp(static_cast<float>(nowTick - st) / 160.0f, 0.0f, 1.0f);
        const float inv = 1.0f - t;
        return 1.0f - inv * inv * inv;
    };

    int curModalId = 0;
    int curModalBtn = -1;
    if (m_model.savePrompt.active) {
        curModalId = 1;
        curModalBtn = m_model.savePrompt.selectedButton;
        if (virtualMouse.valid) {
            for (int i = 0; i < 3; ++i) {
                if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.savePrompt.buttonBounds[i])) {
                    curModalBtn = i;
                    break;
                }
            }
        }
    } else if (m_model.confirmModal.active) {
        curModalId = 2;
        curModalBtn = m_model.confirmModal.selectedButton;
        if (virtualMouse.valid) {
            for (int i = 0; i < 2; ++i) {
                if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.confirmModal.buttonBounds[i])) {
                    curModalBtn = i;
                    break;
                }
            }
        }
    } else if (m_model.multilineModal.active && m_model.isEditingText) {
        curModalId = 4;
        if (virtualMouse.valid) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.multilineModal.confirmBtnBounds)) curModalBtn = 0;
            else if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.multilineModal.cancelBtnBounds)) curModalBtn = 1;
        }
    } else if (m_model.search.active) {
        curModalId = 3;
    } else if (m_model.fileBrowser.active) {
        curModalId = 5;
        if (virtualMouse.valid) {
            if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.fileBrowser.confirmBtnBounds)) curModalBtn = 0;
            else if (PointInRect(virtualMouse.x, virtualMouse.y, m_model.fileBrowser.cancelBtnBounds)) curModalBtn = 1;
        }
    }
    const float modalAlpha = (curModalId != 0) ? getModalAlpha(curModalId) : 1.0f;

    const int modalBtnKey = (curModalId << 4) | (curModalBtn + 1);
    if (m_model.animLastModalBtn != modalBtnKey) {
        m_model.animLastModalBtn = modalBtnKey;
        m_model.modalBtnAnimTick = nowTick;
    }
    const float modalBtnT = (m_model.modalBtnAnimTick > 0)
        ? std::clamp(static_cast<float>(nowTick - m_model.modalBtnAnimTick) / 140.0f, 0.0f, 1.0f)
        : 1.0f;
    const float modalBtnAlpha = 1.0f - (1.0f - modalBtnT) * (1.0f - modalBtnT);

    RenderContext ctx{};
    ctx.dc = dc;
    ctx.theme = &m_theme;
    ctx.model = &m_model;
    ctx.viewport = vp;
    ctx.device = dev;
    ctx.langCode = currentLanguage;
    ctx.mouseX = virtualMouse.x;
    ctx.mouseY = virtualMouse.y;
    ctx.mouseValid = virtualMouse.valid;
    ctx.forceShowCursor = hostCfg.force_gamepad_ui || hostCfg.virtual_gamepad_overlay;
    ctx.openAlpha = openAlpha;
    ctx.focusPulse = focusPulse;
    ctx.focusLineAlpha = focusLineAlpha;
    ctx.hoverAlpha = hoverAlpha;
    ctx.tabInProgress = tabInProgress;
    ctx.tabHoverAlpha = tabHoverAlpha;
    ctx.tabLightPulse = tabLightPulse;
    ctx.keyguideHoverAlpha = keyguideHoverAlpha;
    ctx.modalAlpha = modalAlpha;
    ctx.modalBtnAlpha = modalBtnAlpha;

    dc->SetTransform(D2D1::Matrix3x2F::Identity());
    Widgets::RenderBackdrop(ctx, screenWidth, screenHeight);

    // 纯透明度淡入淡出，不做上下平移动画
    // Pure opacity fade in/out, no vertical slide animation
    const bool useFadeLayer = (openAlpha < 0.999f);
    if (useFadeLayer) {
        D2D1_LAYER_PARAMETERS lp{};
        lp.contentBounds = D2D1::RectF(0.0f, 0.0f, screenWidth, screenHeight);
        lp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
        lp.opacity = openAlpha;
        dc->PushLayer(lp, nullptr);
    }

    dc->SetTransform(D2D1::Matrix3x2F::Scale(vp.scale, vp.scale) *
                     D2D1::Matrix3x2F::Translation(vp.originX, vp.originY));
    // 轻量级图层淡入辅助：仅在 alpha < 0.999 时压入 D2D 图层，静止帧零开销
    // Lightweight opacity-layer helper: pushes a D2D layer only while alpha < 0.999 (zero cost once settled)
    auto renderWithFade = [&](float alpha, auto&& drawFn) {
        if (alpha < 0.999f) {
            D2D1_LAYER_PARAMETERS mlp{};
            mlp.contentBounds = D2D1::RectF(-vp.originX / vp.scale, -vp.originY / vp.scale,
                                            vp.viewW + vp.originX / vp.scale, vp.viewH + vp.originY / vp.scale);
            mlp.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
            mlp.opacity = alpha;
            dc->PushLayer(mlp, nullptr);
            drawFn();
            dc->PopLayer();
        } else {
            drawFn();
        }
    };

    if (ModRegistry::Instance().GetActiveCustomPage().active) {
        // 第三层页面处于激活状态：仅渲染自绘页面与底部按键提示
        // Third-level page is active: render custom page and bottom keyguide only
        Widgets::RenderCustomPage(ctx);
        Widgets::RenderKeyguideBar(ctx);
    } else if (m_model.fileBrowser.active) {
        // 全屏原生风格文件浏览器页面：直接替换设置列表，保持与游戏设置页一致的全屏两栏视觉
        // Full-screen native file browser page: replaces the settings list with matching full-screen two-column layout
        renderWithFade(getModalAlpha(5), [&] { Widgets::RenderFileBrowserModal(ctx); });
        Widgets::RenderKeyguideBar(ctx);
    } else {
        Widgets::RenderChromeAndTabbar(ctx);
        const float tabListAlpha = 0.35f + 0.65f * (1.0f - (1.0f - tabInProgress) * (1.0f - tabInProgress));
        renderWithFade(tabListAlpha, [&] {
            Widgets::RenderSettingList(ctx);
            Widgets::RenderDetailsPanel(ctx);
        });
        Widgets::RenderKeyguideBar(ctx);
    }

    // 若居中搜索弹窗激活，绘制在主内容之上（虚拟键盘与 IME 候选窗之下）
    // If the centered search modal is active, draw it above main content (below virtual keyboard and IME popup)
    if (m_model.search.active) {
        renderWithFade(getModalAlpha(3), [&] { Widgets::RenderSearchBar(ctx); });
    }

    // 若多行文本编辑模态框激活，绘制在主内容之上（虚拟键盘与 IME 候选窗之下）
    // If the multiline text editor modal is active, draw it above main content (below virtual keyboard and IME popup)
    if (m_model.multilineModal.active && m_model.isEditingText) {
        renderWithFade(getModalAlpha(4), [&] { Widgets::RenderMultilineEditModal(ctx); });
    }

    // 若通用确认弹窗激活，绘制在文件浏览器之上
    // If the generic confirm modal is active, draw it above the file browser
    if (m_model.confirmModal.active) {
        renderWithFade(getModalAlpha(2), [&] { Widgets::RenderConfirmModal(ctx); });
    }

    // 若手柄虚拟键盘激活，在底部按键提示栏之上绘制虚拟键盘面板
    // If the gamepad virtual keyboard is active, render it above the main content
    if (m_model.virtualKeyboard.active && m_model.isEditingText) {
        Widgets::RenderVirtualKeyboard(ctx);
    }

    // 绘制游戏原生风格的 TSF/IMM32 输入法候选词弹窗（顶层遮罩弹窗激活时隐藏，避免互相闪烁）
    // Render the game-native TSF/IMM32 IME candidate popup (suppressed while a blocking top modal is active to prevent flicker)
    if (m_model.isEditingText && !m_model.virtualKeyboard.active &&
        !m_model.savePrompt.active && !m_model.confirmModal.active) {
        Widgets::RenderImeCandidatePopup(ctx);
    }

    // 若保存提示弹窗激活，在最顶层绘制模态框
    // If the save prompt modal is active, render it on the topmost layer
    if (m_model.savePrompt.active) {
        renderWithFade(getModalAlpha(1), [&] { Widgets::RenderSavePromptModal(ctx); });
    }

    // 若虚拟手柄测试面板激活，始终绘制在最顶层（光标之下）以便随时测试弹窗与虚拟键盘
    // If the virtual gamepad test panel is active, render it on top (below the cursor) so modals and virtual keyboard can be tested
    if (m_model.virtualGamepad.active) {
        Widgets::RenderVirtualGamepad(ctx);
    }

    // 鼠标光标始终在全界面最顶层统一绘制一次（确保位于 IME 候选窗、所有弹窗与虚拟键盘之上）
    // Always draw the mouse cursor once as the absolute topmost layer (above IME candidate popup, all modals, and virtual keyboard)
    Widgets::RenderCursor(ctx);

    if (useFadeLayer) {
        dc->SetTransform(D2D1::Matrix3x2F::Identity());
        dc->PopLayer();
    }
    return true;
}

// 文件结束：cmm::ui 命名空间闭合
// End of file: closing namespace cmm::ui
} // namespace cmm::ui
