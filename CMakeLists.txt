cmake_minimum_required(VERSION 3.20)
project(CrimsonModMenu C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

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

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

set(MINHOOK_SOURCES
    minhook/src/buffer.c
    minhook/src/hook.c
    minhook/src/trampoline.c
    minhook/src/hde/hde64.c
)

set(CMM_CORE_SOURCES
    src/crimson_mod_menu_main.cpp
    src/core/cmm_log.cpp
    src/core/cmm_config.cpp
    src/mod_discovery/cmm_registry.cpp
    src/bridge/cmm_i18n.cpp
    src/overlay/cmm_overlay_assets.cpp
    src/overlay/cmm_font_loader.cpp
    src/overlay/cmm_overlay_input.cpp
    src/overlay/hook/cmm_function_hooks.cpp
    src/overlay/hook/cmm_present_backend.cpp
    src/overlay/hook/cmm_dxgi_present_hook.cpp
    src/overlay/ui/cmm_ui_theme.cpp
    src/overlay/ui/cmm_ui_model.cpp
    src/overlay/ui/cmm_ui_widgets.cpp
    src/overlay/ui/cmm_ui_controller.cpp
    src/overlay/cmm_overlay_renderer.cpp
    src/overlay/cmm_overlay.cpp
    src/resources/cmm_resources.rc
)

add_library(CrimsonModMenu SHARED
    ${MINHOOK_SOURCES}
    ${CMM_CORE_SOURCES}
)

target_compile_definitions(CrimsonModMenu PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS)

target_include_directories(CrimsonModMenu PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/minhook/include
)

target_link_libraries(CrimsonModMenu PRIVATE
    d3d12
    d3d11
    dxgi
    d3dcompiler
    d2d1
    dwrite
    windowscodecs
    xinput9_1_0
    bcrypt
    version
    psapi
    gdi32
    user32
    imm32
)

set_target_properties(CrimsonModMenu PROPERTIES
    PREFIX ""
    SUFFIX ".asi"
    OUTPUT_NAME "CrimsonModMenu"
)

add_subdirectory(tests/sample_mod)
add_subdirectory(tests/unit_tests)
