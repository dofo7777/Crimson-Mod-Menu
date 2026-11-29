# 文件用途：Crimson Mod Menu 顶层 CMake 构建脚本（宿主 ASI + 示例模组 + 单元测试）
# File purpose: top-level CMake build script for Crimson Mod Menu (host ASI + sample mod + unit tests)
cmake_minimum_required(VERSION 3.20)
project(CrimsonModMenu C CXX)

# 使用 C++23
# Require C++23
set(CMAKE_CXX_STANDARD 23)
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
    src/audio/cmm_ui_audio.cpp
    src/core/cmm_log.cpp
    src/core/cmm_callback_watchdog.cpp
    src/core/cmm_browser_launcher.cpp
    src/core/cmm_background_task.cpp
    src/core/cmm_config.cpp
    src/mod_discovery/cmm_registry.cpp
    src/mod_discovery/cmm_dialogs.cpp
    src/mod_discovery/cmm_toasts.cpp
    src/mod_discovery/cmm_hotkeys.cpp
    src/bridge/cmm_i18n.cpp
    src/overlay/cmm_overlay_assets.cpp
    src/overlay/cmm_font_loader.cpp
    src/overlay/cmm_system_fonts.cpp
    src/overlay/cmm_overlay_input.cpp
    src/overlay/cmm_tsf_ime.cpp
    src/overlay/hook/cmm_function_hooks.cpp
    src/overlay/hook/cmm_present_backend.cpp
    src/overlay/hook/cmm_dxgi_present_hook.cpp
    src/overlay/ui/cmm_ui_theme.cpp
    src/overlay/ui/cmm_ui_font_preview.cpp
    src/overlay/ui/cmm_ui_fourway.cpp
    src/overlay/ui/cmm_ui_model.cpp
    src/overlay/ui/cmm_ui_widgets.cpp
    src/overlay/ui/cmm_ui_controller.cpp
    src/overlay/ui/cmm_ui_dialog.cpp
    src/overlay/ui/cmm_ui_toasts.cpp
    src/overlay/ui/cmm_text_editor_api.cpp
    src/overlay/cmm_overlay_renderer.cpp
    src/overlay/cmm_overlay.cpp
    src/resources/cmm_resources.rc
)

# 构建为共享库（ASI 插件本质是 DLL）
# Build as a shared library (an .asi plugin is a DLL)
add_library(CrimsonModMenu SHARED
    ${MINHOOK_SOURCES}
    ${CMM_CORE_SOURCES}
)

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
    d3d12
    d3d11
    dxgi
    d3dcompiler
    d2d1
    dwrite
    windowscodecs
    xinput9_1_0
    xaudio2
    bcrypt
    version
    psapi
    gdi32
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

# 子目录：示例模组与单元测试
# Subdirectories: sample mod and unit tests
# 从 RCDATA 声明收集全部图片依赖；压缩任意资源后，宿主与测试都必须重新嵌入。
# Collect every image dependency from RCDATA declarations so optimizing any resource rebuilds both host and tests.
set(CMM_RESOURCE_SCRIPT "${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMM_RESOURCE_SCRIPT}")
file(STRINGS "${CMM_RESOURCE_SCRIPT}" CMM_RESOURCE_LINES REGEX "^[A-Za-z0-9_]+[ \t]+RCDATA")
set(CMM_TEXTURE_RESOURCES)
foreach(CMM_RESOURCE_LINE IN LISTS CMM_RESOURCE_LINES)
    if(CMM_RESOURCE_LINE MATCHES "RCDATA[ \t]+\"([^\"]+)\"")
        list(APPEND CMM_TEXTURE_RESOURCES "${CMAKE_SOURCE_DIR}/src/resources/${CMAKE_MATCH_1}")
    endif()
endforeach()
set_property(SOURCE "${CMM_RESOURCE_SCRIPT}" APPEND PROPERTY OBJECT_DEPENDS ${CMM_TEXTURE_RESOURCES})
add_subdirectory(tests/sample_mod)
add_subdirectory(tests/unit_tests)
