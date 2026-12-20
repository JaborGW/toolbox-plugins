# release: the toolbox's own GWCA headers. open: the open GWCA's (github.com/JaborGW/GWCA, branch open-abi), the same
# release's headers plus contracts, which -Wthread-safety and run_speedrun_nullability_analysis check.
set(SPEEDRUN_GWCA_HEADERS "release" CACHE STRING "GWCA headers the speedrun plugins build against: release or open")
set_property(CACHE SPEEDRUN_GWCA_HEADERS PROPERTY STRINGS release open)
set(SPEEDRUN_OPEN_GWCA_DIR "${PROJECT_SOURCE_DIR}/../GWCA" CACHE PATH "Open GWCA checkout (branch open-abi), for SPEEDRUN_GWCA_HEADERS=open")
set(speedrun_release_gwca "${PROJECT_SOURCE_DIR}/Dependencies/GWCA")
if(SPEEDRUN_GWCA_HEADERS STREQUAL "release")
    set(speedrun_gwca_include "${speedrun_release_gwca}/include")
elseif(SPEEDRUN_GWCA_HEADERS STREQUAL "open")
    set(speedrun_gwca_include "${SPEEDRUN_OPEN_GWCA_DIR}/include")
    if(NOT EXISTS "${speedrun_gwca_include}/GWCA/Utilities/Contracts.h")
        message(FATAL_ERROR "SPEEDRUN_GWCA_HEADERS=open needs the open GWCA (github.com/JaborGW/GWCA, branch open-abi) "
                            "in SPEEDRUN_OPEN_GWCA_DIR, now ${SPEEDRUN_OPEN_GWCA_DIR}")
    endif()
    # gwca.dll binds only plugins built against its own release, so a mismatch would only show in game.
    file(READ "${speedrun_release_gwca}/gwca.json" speedrun_gwca_pin)
    string(JSON speedrun_pinned_abi GET "${speedrun_gwca_pin}" abi)
    file(STRINGS "${speedrun_gwca_include}/GWCA/Utilities/Version.h" speedrun_header_abi REGEX "^#define GWCA_ABI_VERSION ")
    string(REGEX REPLACE "^#define GWCA_ABI_VERSION (0x[0-9A-Fa-f]+)u?.*$" "\\1" speedrun_header_abi "${speedrun_header_abi}")
    string(TOUPPER "${speedrun_pinned_abi}" speedrun_pinned_abi_upper)
    string(TOUPPER "${speedrun_header_abi}" speedrun_header_abi_upper)
    if(NOT speedrun_pinned_abi_upper STREQUAL speedrun_header_abi_upper)
        message(FATAL_ERROR "The open GWCA headers (${speedrun_gwca_include}) are ABI ${speedrun_header_abi}, but the toolbox's "
                            "gwca.dll is ${speedrun_pinned_abi} (Dependencies/GWCA/gwca.json): update the open GWCA checkout")
    endif()
    # A stock toolbox's imconfig.h includes <GWCA/include/GWCA/...> from Dependencies/, the release's headers: forward
    # those to the open ones too, or a plugin would compile both copies.
    set(speedrun_gwca_forwarders "${CMAKE_CURRENT_BINARY_DIR}/gwca_forwarders")
    file(GLOB_RECURSE speedrun_open_headers RELATIVE "${speedrun_gwca_include}" "${speedrun_gwca_include}/GWCA/*.h")
    foreach(header IN LISTS speedrun_open_headers)
        file(CONFIGURE OUTPUT "${speedrun_gwca_forwarders}/GWCA/include/${header}" CONTENT "#pragma once\n#include <${header}>\n" @ONLY)
    endforeach()
    # plugin_base's sources are the toolbox's own, compiled into each plugin: the thread check covers the plugins' code.
    get_target_property(speedrun_toolbox_sources plugin_base INTERFACE_SOURCES)
    set_source_files_properties(${speedrun_toolbox_sources} PROPERTIES COMPILE_OPTIONS -Wno-thread-safety)
else()
    message(FATAL_ERROR "SPEEDRUN_GWCA_HEADERS must be release or open, not '${SPEEDRUN_GWCA_HEADERS}'")
endif()
message(STATUS "Speedrun plugins: ${SPEEDRUN_GWCA_HEADERS} GWCA headers (${speedrun_gwca_include})")
include_directories(BEFORE "${speedrun_gwca_include}" ${speedrun_gwca_forwarders})

add_library(speedrun_plugin_common INTERFACE)
target_sources(speedrun_plugin_common INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/DecodedText.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/DirectDialog.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/GameIdInput.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/GwcaExpectations.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/GameIds.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/GamePatterns.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/Hotkeys.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/InstanceProgress.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/PluginBackups.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/PluginChat.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/PluginFooter.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/PluginGui.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/SpeedrunPlugin.h")
target_include_directories(speedrun_plugin_common INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Common")
target_link_libraries(speedrun_plugin_common INTERFACE shell32)

add_library(speedrun_ring_timer INTERFACE)
target_sources(speedrun_ring_timer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/RingTimer.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/RingTimer.cpp")
target_link_libraries(speedrun_ring_timer INTERFACE directxtexloader)

add_library(speedrun_model_names INTERFACE)
target_sources(speedrun_model_names INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/ModelNames.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/ModelNames.cpp")

add_library(speedrun_world_renderer INTERFACE)
target_sources(speedrun_world_renderer INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/WorldRenderer.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Common/WorldRenderer.cpp")
target_include_directories(speedrun_world_renderer INTERFACE ${EARCUT_HPP_INCLUDE_DIRS})

add_library(speedrun_imgui_stdlib INTERFACE)
target_sources(speedrun_imgui_stdlib INTERFACE
    "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.h"
    "${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp")

file(GLOB SCRIPTING_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/Scripting/*.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/Scripting/*.cpp")
add_library(speedrun_scripting INTERFACE)
target_sources(speedrun_scripting INTERFACE ${SCRIPTING_SOURCES})
target_include_directories(speedrun_scripting INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/Scripting")
target_link_libraries(speedrun_scripting INTERFACE speedrun_model_names speedrun_imgui_stdlib)

macro(add_speedrun_world_renderer PLUGIN)
    target_link_libraries(${PLUGIN} PRIVATE speedrun_world_renderer)
    add_dependencies(${PLUGIN} compile_shaders)
endmacro()

macro(add_speedrun_plugin PLUGIN)
    add_library(${PLUGIN} SHARED)
    file(GLOB SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/${PLUGIN}/*.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/${PLUGIN}/*.cpp")
    target_sources(${PLUGIN} PRIVATE ${SOURCES})
    target_include_directories(${PLUGIN} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/${PLUGIN}")
    target_link_libraries(${PLUGIN} PRIVATE plugin_base)
    if(SPEEDRUN_GWCA_HEADERS STREQUAL "open")
        target_compile_options(${PLUGIN} PRIVATE -Wthread-safety)
    endif()
    set_target_properties(${PLUGIN} PROPERTIES PREFIX "" FOLDER "plugins/")
    target_link_libraries(${PLUGIN} PRIVATE speedrun_plugin_common)
    # The toolbox turns format checks off, but plugins print user-written text (split names) through printf-style ImGui calls.
    target_compile_options(${PLUGIN} PRIVATE -Wformat -Wformat-security -Werror=format -Werror=format-security)
endmacro()

add_speedrun_plugin(AgentPopTimer)
target_link_libraries(AgentPopTimer PRIVATE speedrun_ring_timer)
add_speedrun_plugin(DhuumCalculator)
add_speedrun_plugin(DialogsWindow)
add_speedrun_plugin(FlatBowRangeIndicator)
add_speedrun_plugin(GWSplits)
target_link_libraries(GWSplits PRIVATE speedrun_scripting)
target_compile_options(GWSplits PRIVATE ${GWTB_EXCEPTIONS})
target_compile_definitions(GWSplits PRIVATE LiveSplitMode)
add_speedrun_plugin(DeathPenaltyTimer)
target_link_libraries(DeathPenaltyTimer PRIVATE speedrun_ring_timer)
add_speedrun_plugin(Follow)
add_speedrun_plugin(LeechSignetCancel)
add_speedrun_plugin(NightmareCounter)
target_link_libraries(NightmareCounter PRIVATE speedrun_imgui_stdlib)
add_speedrun_plugin(PathingVisualizer)
add_speedrun_world_renderer(PathingVisualizer)
add_speedrun_plugin(PitsSoulsWindow)
add_speedrun_plugin(ProjectileIndicator)
target_link_libraries(ProjectileIndicator PRIVATE speedrun_model_names)
add_speedrun_world_renderer(ProjectileIndicator)
add_speedrun_plugin(RawDialogs)
add_speedrun_plugin(ShadowstepPredictor)
add_speedrun_plugin(SpeedrunScriptingTools)
target_link_libraries(SpeedrunScriptingTools PRIVATE speedrun_scripting)
target_compile_options(SpeedrunScriptingTools PRIVATE ${GWTB_EXCEPTIONS})
add_speedrun_plugin(SkinChanger)
target_link_libraries(SkinChanger PRIVATE speedrun_imgui_stdlib)
add_speedrun_plugin(Slowload)
add_speedrun_plugin(Resync)
add_speedrun_world_renderer(Resync)
add_speedrun_plugin(RouteRecorder)
target_link_libraries(RouteRecorder PRIVATE speedrun_imgui_stdlib)
add_speedrun_plugin(TargetEverything)
add_speedrun_plugin(UseSkill)

add_executable(speedrun_pattern_tests "${CMAKE_CURRENT_SOURCE_DIR}/tests/PatternTests.cpp")
target_link_libraries(speedrun_pattern_tests PRIVATE gwca speedrun_plugin_common)
target_compile_options(speedrun_pattern_tests PRIVATE ${GWTB_EXCEPTIONS})
target_compile_definitions(speedrun_pattern_tests PRIVATE
    SPEEDRUN_TEST_GW_EXE=L"${CMAKE_CURRENT_SOURCE_DIR}/test-data/Gw.exe"
    SPEEDRUN_TEST_GWCA_DLL=L"${PROJECT_SOURCE_DIR}/Dependencies/GWCA/bin/gwca.dll")
target_link_options(speedrun_pattern_tests PRIVATE -municode -Wl,--image-base,0x10000000)
set_target_properties(speedrun_pattern_tests PROPERTIES FOLDER "plugins/")
add_custom_target(run_speedrun_pattern_tests COMMAND $<TARGET_FILE:speedrun_pattern_tests> DEPENDS speedrun_pattern_tests USES_TERMINAL)
set_target_properties(run_speedrun_pattern_tests PROPERTIES FOLDER "plugins/")

find_package(Python3 COMPONENTS Interpreter)
if(SPEEDRUN_GWCA_HEADERS STREQUAL "open" AND Python3_FOUND AND CMAKE_EXPORT_COMPILE_COMMANDS)
    add_custom_target(run_speedrun_nullability_analysis
        COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/analyze_nullability.py" "${CMAKE_BINARY_DIR}/compile_commands.json" "${CMAKE_CURRENT_SOURCE_DIR}"
        USES_TERMINAL)
    set_target_properties(run_speedrun_nullability_analysis PROPERTIES FOLDER "plugins/")
endif()
