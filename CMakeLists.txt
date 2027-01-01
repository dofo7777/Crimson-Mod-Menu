# 文件用途：Crimson Mod Menu 顶层 CMake 构建脚本（宿主 ASI + 示例模组 + 单元测试）
# File purpose: top-level CMake build script for Crimson Mod Menu (host ASI + sample mod + unit tests)
cmake_minimum_required(VERSION 3.20)
cmake_policy(SET CMP0091 NEW)
# 动态链接运行库（/MD），与 MSVC 默认配置一致。
# Link the runtime dynamically (/MD), matching the MSVC default.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
project(CrimsonModMenu C CXX)
# CMake 必须从当前源码树运行，防止复制的工作区引用主检出文件。
# Require CMake to run from this source tree so a copied worktree cannot reference the main checkout.
if(NOT CMM_ALLOW_SOURCE_MISMATCH AND NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    message(FATAL_ERROR "Build from the current worktree source directory: ${CMAKE_CURRENT_SOURCE_DIR}")
endif()

# 直接使用 CMake 构建时也根据输入更新内嵌配置与第三方许可。
# Regenerate embedded configuration and third party notices from their inputs in direct CMake builds too.
# 优先使用 Windows PowerShell；错误缓存的 PowerShell 路径只在 CMake 配置时清除。
# Prefer Windows PowerShell; remove a stale cached PowerShell path during CMake configuration only.
if(CMM_POWERSHELL AND NOT EXISTS "${CMM_POWERSHELL}")
    unset(CMM_POWERSHELL CACHE)
endif()
find_program(CMM_POWERSHELL NAMES powershell REQUIRED)
file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/generated")
add_custom_command(OUTPUT "${CMAKE_SOURCE_DIR}/generated/cmm_default_config.h"
    COMMAND "${CMM_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/scripts/generate-default-config.ps1"
        -InputPath "${CMAKE_SOURCE_DIR}/config/CrimsonModMenu.ini" -OutputPath "${CMAKE_SOURCE_DIR}/generated/cmm_default_config.h"
    DEPENDS config/CrimsonModMenu.ini scripts/generate-default-config.ps1 VERBATIM)
add_custom_command(OUTPUT "${CMAKE_SOURCE_DIR}/generated/cmm_licenses.h"
    COMMAND "${CMM_POWERSHELL}" -NoProfile -ExecutionPolicy Bypass -File "${CMAKE_SOURCE_DIR}/scripts/generate-license-header.ps1"
        -InputPath "${CMAKE_SOURCE_DIR}/Licenses.txt"
        -OutputPath "${CMAKE_SOURCE_DIR}/generated/cmm_licenses.h"
    DEPENDS Licenses.txt scripts/generate-license-header.ps1 VERBATIM)
add_custom_target(cmm_generated_headers DEPENDS
    "${CMAKE_SOURCE_DIR}/generated/cmm_default_config.h" "${CMAKE_SOURCE_DIR}/generated/cmm_licenses.h")

# 使用 C++20
# Require C++20
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# MSVC 编译选项：警告等级 3、多进程编译、UTF-8 源码、禁用不安全函数警告、Unicode 字符集等
# MSVC compile options: warning level 3, multi-process build, UTF-8 sources, silence unsafe-CRT warnings, Unicode charset, etc.
if(MSVC)
    add_compile_options(
        /W3
        /MP
        /utf-8
        /D_CRT_SECURE_NO_WARNINGS
        /DUNICODE
        /D_UNICODE
        /DNOMINMAX
        /DWIN32_LEAN_AND_MEAN
    )
endif()

# 可执行文件与库统一输出到 build/bin
# Put all executables and libraries under build/bin
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

include(cmake/NativeText.cmake)

# MinHook 钩子库源码
# MinHook hooking library sources
set(MINHOOK_SOURCES
    minhook/src/buffer.c
    minhook/src/hook.c
    minhook/src/trampoline.c
    minhook/src/hde/hde64.c
)

# （CrimsonModMenu.asi）全部源码
# All host (CrimsonModMenu.asi) sources
set(CMM_CORE_SOURCES
    src/crimson_mod_menu_main.cpp
    src/api/cmm_api_dispatch.cpp
    src/api/cmm_api_v1.cpp
    src/api/cmm_api_v2.cpp
    src/audio/cmm_ui_audio.cpp
    src/core/cmm_log.cpp
    src/core/cmm_thread_dump.cpp
    src/core/cmm_log_export.cpp
    src/core/cmm_diagnostics.cpp
    src/core/cmm_environment.cpp
    src/core/cmm_mod_log.cpp
    src/core/cmm_memory_scanner.cpp
    src/core/cmm_callback_watchdog.cpp
    src/core/cmm_browser_launcher.cpp
    src/core/cmm_background_task.cpp
    src/core/cmm_file_browser.cpp
    src/core/cmm_config.cpp
    src/core/cmm_game_session.cpp
    src/mod_discovery/cmm_registry.cpp
    src/mod_discovery/cmm_mod_persistence.cpp
    src/mod_discovery/cmm_dialogs.cpp
    src/mod_discovery/cmm_hotkeys.cpp
    src/mod_discovery/cmm_charts.cpp
    src/mod_discovery/cmm_toasts.cpp
    src/mod_discovery/cmm_mod_enabled.cpp
    src/bridge/cmm_i18n.cpp
    src/overlay/cmm_overlay_assets.cpp
    src/overlay/cmm_font_loader.cpp
    src/overlay/cmm_font_stack.cpp
    src/overlay/cmm_system_fonts.cpp
    src/overlay/cmm_overlay_input.cpp
    src/overlay/cmm_tsf_ime.cpp
    src/overlay/hook/cmm_function_hooks.cpp
    src/overlay/hook/cmm_managed_hooks.cpp
    src/overlay/hook/cmm_gpu_compositor.cpp
    src/overlay/hook/cmm_frame_capture.cpp
    src/overlay/hook/cmm_dxgi_hook.cpp
    src/ui_hook/cmm_ui_hook.cpp
    src/overlay/hook/cmm_hook_diagnostics.cpp
    src/overlay/ui/cmm_ui_theme.cpp
    src/overlay/ui/cmm_ui_font_preview.cpp
    src/overlay/ui/cmm_ui_fourway.cpp
    src/overlay/ui/cmm_ui_model.cpp
    src/overlay/ui/cmm_ui_controls.cpp
    src/overlay/ui/cmm_ui_widgets.cpp
    src/overlay/ui/cmm_ui_hud.cpp
    src/overlay/ui/cmm_ui_chart.cpp
    src/overlay/ui/cmm_ui_toast.cpp
    src/overlay/ui/cmm_ui_controller.cpp
    src/overlay/ui/cmm_ui_dialog.cpp
    src/overlay/ui/cmm_radial_menu.cpp
    src/overlay/ui/cmm_text_editor_api.cpp
    src/overlay/cmm_overlay_renderer.cpp
    src/overlay/cmm_overlay.cpp
    src/rendering/cmm_gfx.cpp
    src/rendering/cmm_gpu_draw.cpp
    src/resources/cmm_resources.rc
)

# 构建为共享库（ASI 插件本质是 DLL）
# Build as a shared library (an .asi plugin is a DLL)
add_library(cmm_miniz STATIC third_party/miniz/miniz.c)
target_include_directories(cmm_miniz SYSTEM PUBLIC third_party/miniz)
target_compile_definitions(cmm_miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_ZLIB_COMPATIBLE_NAMES)

add_library(cmm_libtess2 STATIC
    third_party/libtess2/Source/bucketalloc.c
    third_party/libtess2/Source/dict.c
    third_party/libtess2/Source/geom.c
    third_party/libtess2/Source/mesh.c
    third_party/libtess2/Source/priorityq.c
    third_party/libtess2/Source/sweep.c
    third_party/libtess2/Source/tess.c
)
target_include_directories(cmm_libtess2 SYSTEM PUBLIC third_party/libtess2/Include)

add_library(CrimsonModMenu SHARED
    ${MINHOOK_SOURCES}
    ${CMM_CORE_SOURCES}
    src/resources/cmm_version.rc
)
add_dependencies(CrimsonModMenu cmm_generated_headers)

# 宿主导出符号的编译宏
# Compile definition for exporting host symbols
target_compile_definitions(CrimsonModMenu PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS)

# 头文件搜索路径：公开接口、内部源码、MinHook、生成的嵌入头文件
# Include paths: public headers, internal sources, MinHook, generated embedded headers
target_include_directories(CrimsonModMenu PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/generated
    ${CMAKE_SOURCE_DIR}/minhook/include
)

# 链接 DirectX / 图形 / 输入 / 系统相关库
# Link DirectX, graphics, input and system libraries
target_link_libraries(CrimsonModMenu PRIVATE
    cmm_native_text
    cmm_miniz
    cmm_libtess2
    cmm_libwebpdecoder
    cmm_stb_vorbis
    d3d12
    d3d11
    dxgi
    d3dcompiler
    xinput9_1_0
    xaudio2
    bcrypt
    version
    psapi
    pdh
    user32
    imm32
    ole32
    oleaut32
    advapi32
    shlwapi
    shell32
)

# 输出文件名为 CrimsonModMenu.asi（无 lib 前缀、.asi 后缀）
# Output file name CrimsonModMenu.asi (no lib prefix, .asi suffix)
set_target_properties(CrimsonModMenu PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "CrimsonModMenu"
)
add_subdirectory(src/integrations/bsx_lua)
add_subdirectory(src/integrations/ini_bridge)

# 子目录：示例模组与单元测试
# Subdirectories: sample mod and unit tests
# 从 RCDATA 声明收集全部图片依赖；压缩任意资源后，宿主与测试都必须重新嵌入。
# Collect every image dependency from RCDATA declarations so optimizing any resource rebuilds both host and tests.
set(CMM_RESOURCE_SCRIPT "${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMM_RESOURCE_SCRIPT}")
file(STRINGS "${CMM_RESOURCE_SCRIPT}" CMM_RESOURCE_LINES REGEX "^[A-Za-z0-9_]+[ \t]+RCDATA")
# 内嵌图片使用 WebP：WIC 不解 WebP，仓库内嵌 libwebp 解码器（仅解码）。
# Embedded images use WebP; WIC cannot decode WebP, so the repo vendors the libwebp decoder (decode only).
add_subdirectory(third_party/libwebp)
# 内嵌音效使用 Ogg Vorbis，由仓库内嵌 stb_vorbis 在运行时解码。
# Embedded audio uses Ogg Vorbis, decoded at runtime by the vendored stb_vorbis decoder.
add_subdirectory(third_party/stb_vorbis)

set(CMM_TEXTURE_RESOURCES)
foreach(CMM_RESOURCE_LINE IN LISTS CMM_RESOURCE_LINES)
    if(CMM_RESOURCE_LINE MATCHES "RCDATA[ \t]+\"([^\"]+)\"")
        list(APPEND CMM_TEXTURE_RESOURCES "${CMAKE_SOURCE_DIR}/src/resources/${CMAKE_MATCH_1}")
    endif()
endforeach()
set_property(SOURCE "${CMM_RESOURCE_SCRIPT}" APPEND PROPERTY OBJECT_DEPENDS ${CMM_TEXTURE_RESOURCES})
add_subdirectory(tests/sample_mod)
# 本地示例需要显式开启，且仅构建可用的示例目录。
# Local examples are opt-in, and only available example directories are built.
option(CMM_BUILD_LOCAL_EXAMPLES "Build optional local example mods when present" OFF)
if(CMM_BUILD_LOCAL_EXAMPLES)
    foreach(example IN ITEMS cdghost cdmessages)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/${example}/CMakeLists.txt")
            add_subdirectory(examples/${example})
        endif()
    endforeach()
endif()
add_subdirectory(tests/unit_tests)
add_dependencies(cmm_unit_tests cmm_generated_headers)
