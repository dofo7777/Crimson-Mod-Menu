add_executable(cmm_unit_tests
    test_main.cpp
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
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_present_backend.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_function_hooks.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/hook/cmm_dxgi_present_hook.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_theme.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_model.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_widgets.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/ui/cmm_ui_controller.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay_renderer.cpp
    ${CMAKE_SOURCE_DIR}/src/overlay/cmm_overlay.cpp
    ${CMAKE_SOURCE_DIR}/src/resources/cmm_resources.rc
)

target_compile_definitions(cmm_unit_tests PRIVATE CRIMSON_MOD_MENU_HOST_EXPORTS CMM_UNIT_TESTS)

target_include_directories(cmm_unit_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/minhook/include
)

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
)

add_dependencies(cmm_unit_tests sample_mod)
