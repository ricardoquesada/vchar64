# Headless CTest suite definitions for VChar64.
#
# Every unit test executable uses QTEST_GUILESS_MAIN (QCoreApplication) and links
# strictly against `vchar64_core` or `vchar64_net` with zero Qt6::Widgets dependency.
# This guarantees compile-time failure if UI symbols leak into headless libraries
# and allows tests to run in CI without X11, Wayland, or xvfb-run.

function(vchar64_add_core_unit_test target_name source_file)
    qt_add_executable(${target_name}
        ${source_file}
    )

    target_compile_definitions(${target_name} PRIVATE
        SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )

    target_link_libraries(${target_name} PRIVATE
        vchar64_core
        Qt6::Test
        vchar64_warnings
    )

    add_test(NAME ${target_name} COMMAND ${target_name})
endfunction()

vchar64_add_core_unit_test(tst_state_and_commands src/tst_state_and_commands.cpp)
vchar64_add_core_unit_test(tst_stateimport src/tst_stateimport.cpp)
vchar64_add_core_unit_test(tst_stateexport src/tst_stateexport.cpp)
vchar64_add_core_unit_test(tst_assetoptimizer src/tst_assetoptimizer.cpp)
vchar64_add_core_unit_test(tst_fontimporter src/tst_fontimporter.cpp)
# Offscreen QPA tests on Windows use QBasicFontDatabase, which requires
# QT_QPA_FONTDIR to discover host TrueType fonts (C:/Windows/Fonts).
set(_vchar64_offscreen_env "QT_QPA_PLATFORM=offscreen")
if(WIN32)
    set(_vchar64_win_sysroot "$ENV{SystemRoot}")
    if(_vchar64_win_sysroot STREQUAL "")
        set(_vchar64_win_sysroot "C:/Windows")
    endif()
    file(TO_CMAKE_PATH "${_vchar64_win_sysroot}/Fonts" _vchar64_win_fonts_dir)
    list(APPEND _vchar64_offscreen_env "QT_QPA_FONTDIR=${_vchar64_win_fonts_dir}")
endif()

vchar64_add_core_unit_test(tst_fontimporter_raster src/tst_fontimporter_raster.cpp)
set_tests_properties(tst_fontimporter_raster PROPERTIES
    ENVIRONMENT "${_vchar64_offscreen_env}"
)
vchar64_add_core_unit_test(tst_fontkerning src/tst_fontkerning.cpp)
vchar64_add_core_unit_test(tst_imageconverter src/tst_imageconverter.cpp)
vchar64_add_core_unit_test(tst_materials_terrains_and_tools src/tst_materials_terrains_and_tools.cpp)
vchar64_add_core_unit_test(tst_viewport_navigation src/tst_viewport_navigation.cpp)

# Links vchar64_net (transitively pulling vchar64_core + Qt6::Network) to test
# ClipboardCodec, C64 screen/color builders, async ServerPreview, and AutoUpdater.
qt_add_executable(tst_clipboard_and_network
    src/tst_clipboard_and_network.cpp
)

target_compile_definitions(tst_clipboard_and_network PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

target_link_libraries(tst_clipboard_and_network PRIVATE
    vchar64_net
    Qt6::Test
    vchar64_warnings
)

add_test(NAME tst_clipboard_and_network COMMAND tst_clipboard_and_network)

# Links vchar64_core to test entities, ASM dialects, RLE/bundle exports,
# PETSCII/CRT/VPL filters, Room Grids, and end-to-end headless vchar64-cli runs.
qt_add_executable(tst_entities_export_and_cli
    src/tst_entities_export_and_cli.cpp
)

add_dependencies(tst_entities_export_and_cli vchar64-cli)

target_compile_definitions(tst_entities_export_and_cli PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    VCHAR64_CLI_PATH="$<TARGET_FILE:vchar64-cli>"
)

target_link_libraries(tst_entities_export_and_cli PRIVATE
    vchar64_core
    Qt6::Test
    vchar64_warnings
)

add_test(NAME tst_entities_export_and_cli COMMAND tst_entities_export_and_cli)

# Tests tile/char animations, hardware profiles, expanded key maps, and
# vchar64-cli info output.
qt_add_executable(tst_animations_profiles_and_keymaps
    src/tst_animations_profiles_and_keymaps.cpp
)

add_dependencies(tst_animations_profiles_and_keymaps vchar64-cli)

target_compile_definitions(tst_animations_profiles_and_keymaps PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    VCHAR64_CLI_PATH="$<TARGET_FILE:vchar64-cli>"
)

target_link_libraries(tst_animations_profiles_and_keymaps PRIVATE
    vchar64_core
    Qt6::Test
    vchar64_warnings
)

add_test(NAME tst_animations_profiles_and_keymaps COMMAND tst_animations_profiles_and_keymaps)

# Links strictly against vchar64_vice (Qt6::Core + Qt6::Gui, zero Qt6::Widgets
# and zero Qt6::Network) to test VICE snapshot parsing, C128 multi-bank RAM,
# ripping, v1/v2 recipes, map scanning, and incremental project merging.
qt_add_executable(tst_vice_studio
    src/tst_vice_studio.cpp
)

target_compile_definitions(tst_vice_studio PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

target_link_libraries(tst_vice_studio PRIVATE
    vchar64_vice
    Qt6::Test
    vchar64_warnings
)

add_test(NAME tst_vice_studio COMMAND tst_vice_studio)

# Offscreen Qt6::Widgets end-to-end GUI workflow tests (Materials, Terrains,
# Entities, Animations, Key Maps, Hardware Profiles, and VICE Ripper).
qt_add_executable(tst_gui_workflows
    src/tst_gui_workflows.cpp
    ${CMAKE_SOURCE_DIR}/src/resources.qrc
)

target_compile_definitions(tst_gui_workflows PRIVATE
    SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)

target_link_libraries(tst_gui_workflows PRIVATE
    vchar64_ui
    Qt6::Test
    vchar64_warnings
)

add_test(NAME tst_gui_workflows COMMAND tst_gui_workflows)
set_tests_properties(tst_gui_workflows PROPERTIES
    ENVIRONMENT "${_vchar64_offscreen_env}"
)
