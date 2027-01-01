# 文件用途：单元测试可执行文件（cmm_unit_tests.exe）的构建配置
# File purpose: build configuration for the unit-test executable (cmm_unit_tests.exe)

# 独立宿主验证协商失败与重试；纯 C 源文件验证 ABI 可用性。
# An independent host verifies negotiation failure and retry; C sources validate ABI usability.
add_library(cmm_api_query_host SHARED api_host_fixture.c)
target_include_directories(cmm_api_query_host PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(cmm_api_query_host PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS)
set_target_properties(cmm_api_query_host PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

add_executable(cmm_unit_tests
    test_main.cpp
    test_tab_scroll.cpp
    test_key_hints.cpp
    test_audit_regressions.cpp
    test_native_input.cpp
    test_hook_pool.cpp
    test_callback_watchdog.cpp
    test_api_versions.cpp
    test_blend_pixels.cpp
    test_sdk_compat.cpp
    test_sdk_compat_ansi.cpp
    test_sdk_app.cpp
    test_game_fonts.cpp
    test_ui_audio.cpp
    test_dialogs.cpp
    test_game_session.cpp
    test_restart_required.cpp
    test_discard_changes.cpp
    test_ini_bridge.cpp
    ${CMM_INI_BRIDGE_SOURCES}
    test_host_persistence.cpp
    test_managed_services.cpp
    test_api_c.c
    ${CMAKE_SOURCE_DIR}/src/api/cmm_api_dispatch.cpp
    ${CMAKE_SOURCE_DIR}/src/api/cmm_api_v1.cpp
    ${CMAKE_SOURCE_DIR}/src/audio/cmm_ui_audio.cpp
    test_binding_step.cpp
    test_hotkeys.cpp
    test_native_keyguide.cpp
    test_mod_homepage.cpp
    test_visible_items.cpp
    test_mod_enabled.cpp
    test_mod_lifecycle.cpp
    test_font_preview.cpp
    test_row_material.cpp
    test_texture_integrity.cpp
    test_mouse_click_effect.cpp
    test_render_performance.cpp
    test_rebuild_cost.cpp
    test_control_refinements.cpp
    test_chart_control.cpp
    test_text_layout.cpp
    test_gfx_surface.cpp
    cmm_headless_render.cpp
    test_headless_render.cpp
    test_gpu_layer_pixels.cpp
    test_layer_filter_pixels.cpp
    test_path_draw.cpp
    test_public_page_route.cpp
    test_custom_pages_and_controls.cpp
    test_cr_text_route.cpp
    test_api_gfx_parity.cpp
    test_diagnostics.cpp
    test_thread_dump.cpp
    test_support_package.cpp
    test_toasts.cpp
    test_tooltips.cpp
    test_close_escape.cpp
    test_alt_f4_quit.cpp
    test_capture_lifecycle.cpp
    test_wndproc_subclass.cpp
    test_xinput_cursor.cpp
    test_deferred_target.cpp
    test_text_editor.cpp
    test_ime_text_store.cpp
    test_radial_menu.cpp
    test_radial_favorites.cpp
    ${CMAKE_SOURCE_DIR}/minhook/src/buffer.c
    ${CMAKE_SOURCE_DIR}/minhook/src/hook.c
    ${CMAKE_SOURCE_DIR}/minhook/src/trampoline.c
    ${CMAKE_SOURCE_DIR}/minhook/src/hde/hde64.c
    ${CMAKE_SOURCE_DIR}/src/core/cmm_log.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_log_export.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_thread_dump.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_diagnostics.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_environment.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_mod_log.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_memory_scanner.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_callback_watchdog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_browser_launcher.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_background_task.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_file_browser.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_config.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cmm_game_session.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_registry.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_mod_persistence.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_dialogs.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_hotkeys.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_charts.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_toasts.cpp
    ${CMAKE_SOURCE_DIR}/src/mod_discovery/cmm_mod_enabled.cpp
    ${CMAKE_SOURCE_DIR}/src/bridge/cmm_i18n.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_assets.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_font_loader.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_font_stack.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_system_fonts.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_input.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_tsf_ime.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_gpu_compositor.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_frame_capture.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_function_hooks.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_managed_hooks.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_dxgi_hook.cpp
    ${CMAKE_SOURCE_DIR}/src/ui_hook/cmm_ui_hook.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_hook_diagnostics.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_theme.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_font_preview.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_fourway.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_model.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_controls.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_chart.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_hud.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_toast.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_controller.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_radial_menu.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_text_editor_api.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_renderer.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay.cpp
    ${CMAKE_SOURCE_DIR}/src/rendering/cmm_gfx.cpp
    ${CMAKE_SOURCE_DIR}/src/rendering/cmm_gpu_draw.cpp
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
    cmm_native_text
    dbghelp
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

# 测试依赖示例模组先构建（用于模组发现相关测试）
# Unit tests depend on sample_mod being built first (for mod-discovery tests)
add_dependencies(cmm_unit_tests sample_mod cmm_api_query_host)
set_target_properties(cmm_unit_tests PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)

# 测试与宿主追踪同一组完整图片依赖，防止资源优化后仍测试旧的内嵌图片。
# Tests and host track the same complete image dependencies to avoid testing stale embedded assets after optimization.
set_property(SOURCE "${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc" APPEND PROPERTY OBJECT_DEPENDS
    ${CMM_TEXTURE_RESOURCES})
