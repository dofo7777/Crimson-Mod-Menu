# 文件用途：单元测试可执行文件（cmm_unit_tests.exe）的构建配置
# File purpose: build configuration for the unit-test executable (cmm_unit_tests.exe)

# 独立旧宿主和版本协商宿主验证动态加载兼容性；纯 C 源文件同时检验公开 ABI 的 C 可用性。
# Independent legacy and negotiating hosts verify dynamic loading compatibility; C sources also validate the public C ABI.
add_library(cmm_api_legacy_host SHARED api_host_fixture.c)
add_library(cmm_api_query_host SHARED api_host_fixture.c)
foreach(api_fixture cmm_api_legacy_host cmm_api_query_host)
    target_include_directories(${api_fixture} PRIVATE ${CMAKE_SOURCE_DIR}/include)
    target_compile_definitions(${api_fixture} PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS)
    set_target_properties(${api_fixture} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
endforeach()
target_compile_definitions(cmm_api_query_host PRIVATE CMM_FIXTURE_QUERY)

add_executable(cmm_unit_tests
    test_main.cpp
    test_api_versions.cpp
    test_api_c.c
    ${CMAKE_SOURCE_DIR}/src/api/cmm_api_dispatch.cpp
    ${CMAKE_SOURCE_DIR}/src/api/cmm_api_v1.cpp
    test_binding_step.cpp
    test_native_keyguide.cpp
    test_row_material.cpp
    test_mouse_click_effect.cpp
    test_render_performance.cpp
    test_control_refinements.cpp
    test_close_escape.cpp
    test_text_editor.cpp
    test_ime_text_store.cpp
    ${CMAKE_SOURCE_DIR}/minhook/src/buffer.c
    ${CMAKE_SOURCE_DIR}/minhook/src/hook.c
    ${CMAKE_SOURCE_DIR}/minhook/src/trampoline.c
    ${CMAKE_SOURCE_DIR}/minhook/src/hde/hde64.c
    ${CMAKE_SOURCE_DIR}/src/core/cmm_log.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_config.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_registry.cpp
    ${CMAKE_SOURCE_DIR}/src/bridge/cmm_i18n.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_assets.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_font_loader.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_input.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_tsf_ime.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_present_backend.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_function_hooks.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_dxgi_present_hook.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_theme.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_fourway.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_model.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_controller.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_text_editor_api.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_renderer.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay.cpp
    ${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc
)

# 宿主导出宏 + 单元测试专用宏
# Host export macro plus the unit-test-only macro
target_compile_definitions(cmm_unit_tests PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS CMM_UNIT_TESTS)

# 头文件搜索路径与宿主目标一致
# Include paths match the host target
target_include_directories(cmm_unit_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/generated
    ${CMAKE_SOURCE_DIR}/minhook/include
)

# 链接与宿主相同的系统库
# Link the same system libraries as the host
target_link_libraries(cmm_unit_tests PRIVATE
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
    ole32
    oleaut32
    advapi32
    shlwapi
)

# 测试依赖示例模组先构建（用于模组发现相关测试）
# Unit tests depend on sample_mod being built first (for mod-discovery tests)
add_dependencies(cmm_unit_tests sample_mod cmm_api_legacy_host cmm_api_query_host)
set_target_properties(cmm_unit_tests PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

# 测试与宿主必须加载同一版原创图集，防止图像更新却沿用旧资源对象。
# Tests and host must load the same original atlas revision rather than a stale resource object after image edits.
set_property(SOURCE "${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc" APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_SOURCE_DIR}/src/resources/textures/cmm_function_icons.png"
    "${CMAKE_SOURCE_DIR}/src/resources/textures/cmm_mod_menu.png")
