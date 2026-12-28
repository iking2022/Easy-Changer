cmake_minimum_required(VERSION 3.21)

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(deadlock_skin_mod LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

if(MSVC)
    add_compile_options(/W3 /MP /utf-8)
endif()

add_library(skinmod_core STATIC
    src/core/log.cpp
    src/core/memory.cpp
    src/core/paths.cpp
    src/sdk/iface.cpp
    src/sdk/schema.cpp
)

target_include_directories(skinmod_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/dezlock-dump
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
)

target_link_libraries(skinmod_core PUBLIC Psapi.lib)

add_executable(test_core
    tests/test_core.cpp
)
target_link_libraries(test_core PRIVATE skinmod_core)
add_test(NAME test_core COMMAND test_core)

add_custom_command(
    OUTPUT "${CMAKE_CURRENT_SOURCE_DIR}/dist/setup.bat"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup.bat"
        "${CMAKE_CURRENT_SOURCE_DIR}/dist/setup.bat"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/setup.bat"
    COMMENT "Staging setup.bat to dist/"
)
add_custom_target(stage_setup
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/dist/setup.bat"
)

add_executable(skinmod_boot WIN32
    src/boot/boot_main.cpp
    src/boot/command_line.cpp
)
target_link_libraries(skinmod_boot PRIVATE skinmod_core Shell32.lib User32.lib)
add_dependencies(skinmod_boot stage_setup)
add_custom_command(TARGET skinmod_boot POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:skinmod_boot>"
        "${CMAKE_CURRENT_SOURCE_DIR}/dist/skinmod_boot.exe"
    COMMENT "Staging skinmod_boot.exe to dist/"
)

add_executable(test_boot_target
    tests/test_boot_target.cpp
)

add_executable(test_boot
    tests/test_boot.cpp
    src/boot/command_line.cpp
)
target_link_libraries(test_boot PRIVATE skinmod_core Shell32.lib)
add_dependencies(test_boot test_boot_target)
add_test(NAME test_boot COMMAND test_boot $<TARGET_FILE:test_boot_target>)

add_library(skinmod_catalog STATIC
    src/catalog/servers.cpp
    src/catalog/packages.cpp
    src/catalog/images.cpp
    src/catalog/catalog.cpp
)
target_link_libraries(skinmod_catalog PUBLIC
    skinmod_core
    skinmod_runtime
    winhttp
    advapi32
    windowscodecs
    ole32
)

add_executable(test_servers tests/test_servers.cpp)
target_link_libraries(test_servers PRIVATE skinmod_catalog)
add_test(NAME test_servers COMMAND test_servers)

add_executable(test_packages
    tests/test_packages.cpp
)
target_link_libraries(test_packages PRIVATE skinmod_catalog)
add_test(NAME test_packages
    COMMAND test_packages "${CMAKE_CURRENT_SOURCE_DIR}/dist/tools/7z.exe"
)

add_executable(test_catalog
    tests/test_catalog.cpp
)
target_link_libraries(test_catalog PRIVATE skinmod_catalog)
add_test(NAME test_catalog
    COMMAND test_catalog "${CMAKE_CURRENT_SOURCE_DIR}/dist/assets"
)

add_library(minhook STATIC
    third_party/minhook/buffer.cpp
    third_party/minhook/hook.cpp
    third_party/minhook/trampoline.cpp
    third_party/minhook/hde/hde32.cpp
    third_party/minhook/hde/hde64.cpp
)
target_include_directories(minhook PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook
)

add_library(skinmod_runtime STATIC
    src/runtime/runtime.cpp
    src/runtime/game_tick.cpp
)
target_link_libraries(skinmod_runtime PUBLIC
    skinmod_core
    minhook
)

add_executable(test_runtime
    tests/test_runtime.cpp
    src/runtime/game_tick.cpp
)
target_link_libraries(test_runtime PRIVATE
    skinmod_core
    minhook
)
add_dependencies(test_runtime skinmod_runtime)
add_test(NAME test_runtime COMMAND test_runtime)

add_library(skinmod_ui STATIC
    src/ui/ui_controller.cpp
    src/ui/panorama_bridge.cpp
)
target_link_libraries(skinmod_ui PUBLIC
    skinmod_catalog
    skinmod_runtime
    skinmod_core
    minhook
    Shell32.lib
    User32.lib
)

add_executable(test_ui_controller
    tests/test_ui_controller.cpp
)
target_link_libraries(test_ui_controller PRIVATE skinmod_ui)
add_test(NAME test_ui_controller COMMAND test_ui_controller)
find_program(NODE_EXECUTABLE NAMES node)
if(NODE_EXECUTABLE)
    add_test(NAME test_ui_bundle
        COMMAND "${NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ui_bundle.js"
                "$<TARGET_FILE:test_ui_controller>")
endif()

set(menu_assets heroes.json portraits.json easychanger.png Phosphor-LICENSE.txt)
list(TRANSFORM menu_assets PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/assets/" OUTPUT_VARIABLE asset_sources)
list(TRANSFORM menu_assets PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/dist/assets/" OUTPUT_VARIABLE asset_outputs)
add_custom_command(
    OUTPUT ${asset_outputs}
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/dist/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${asset_sources} "${CMAKE_CURRENT_SOURCE_DIR}/dist/assets/"
    DEPENDS ${asset_sources}
    COMMENT "Staging assets to dist/assets/"
    VERBATIM
)
add_custom_target(stage_assets DEPENDS ${asset_outputs})
add_dependencies(test_catalog stage_assets)

add_library(skinmod SHARED
    src/dllmain.cpp
)
target_link_libraries(skinmod PRIVATE
    skinmod_ui
    skinmod_catalog
    skinmod_runtime
    skinmod_core
    minhook
    Shell32.lib
    Ole32.lib
)
add_dependencies(skinmod stage_assets stage_setup)
add_custom_command(TARGET skinmod POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/dist"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:skinmod>"
        "${CMAKE_CURRENT_SOURCE_DIR}/dist/skinmod.dll"
    COMMENT "Staging skinmod.dll to dist/"
)

add_executable(test_dll_smoke
    tests/test_dll_smoke.cpp
)
add_dependencies(test_dll_smoke skinmod skinmod_boot)
add_test(NAME test_dll_smoke
    COMMAND test_dll_smoke "${CMAKE_CURRENT_SOURCE_DIR}/dist/skinmod.dll"
)
