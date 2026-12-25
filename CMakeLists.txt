cmake_minimum_required(VERSION 3.20)

# Set the deployment target before CMake initializes the Apple toolchain.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(codeeditor VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

file(GLOB_RECURSE CODEEDITOR_UI_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/codeeditor/*.cpp")

huxerui_add_library(codeeditor
        SOURCES
            ${CODEEDITOR_UI_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::CodeEditor ALIAS codeeditor)

option(HUXERUI_CODEEDITOR_BUILD_LSP "Build the optional language client" OFF)
if (HUXERUI_CODEEDITOR_BUILD_LSP)
    option(HUXERUI_CODEEDITOR_LSP_STDIO "Enable local language server processes on desktop" ON)
    set(CODEEDITOR_PROCESS_SOURCE "")
    if (HUXERUI_CODEEDITOR_LSP_STDIO AND WIN32)
        set(CODEEDITOR_PROCESS_SOURCE src/lsp/process_windows.cpp)
    elseif (HUXERUI_CODEEDITOR_LSP_STDIO AND CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
        set(CODEEDITOR_PROCESS_SOURCE src/lsp/process_posix.cpp)
    endif ()
    huxerui_add_library(codeeditor_lsp SOURCES
            src/lsp/client.cpp src/lsp/editor.cpp src/lsp/features.cpp src/lsp/decorations.cpp src/lsp/actions.cpp
            src/lsp/transport.cpp ${CODEEDITOR_PROCESS_SOURCE})
    add_library(HuxerUI::CodeEditorLSP ALIAS codeeditor_lsp)
    huxerui_use_library(codeeditor_lsp TARGET HuxerUI::CodeEditor PUBLIC)
endif ()

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

if (WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

file(GLOB_RECURSE CODEEDITOR_CORE_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp")

add_library(codeeditor_core OBJECT ${CODEEDITOR_CORE_SOURCE_FILES})
target_compile_features(codeeditor_core PUBLIC cxx_std_20)
set_target_properties(codeeditor_core PROPERTIES
        CXX_EXTENSIONS OFF
        POSITION_INDEPENDENT_CODE ON
)
target_include_directories(codeeditor_core
        PUBLIC
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
)
if (TARGET HuxerUI::huxerui_static)
    target_include_directories(codeeditor_core PUBLIC $<TARGET_PROPERTY:HuxerUI::huxerui_static,INTERFACE_INCLUDE_DIRECTORIES>)
elseif (TARGET HuxerUI::huxerui)
    target_include_directories(codeeditor_core PUBLIC $<TARGET_PROPERTY:HuxerUI::huxerui,INTERFACE_INCLUDE_DIRECTORIES>)
endif ()
target_compile_definitions(codeeditor_core PRIVATE CODEEDITOR_SEARCH_IMPL_STD=1)

target_sources(codeeditor PRIVATE $<TARGET_OBJECTS:codeeditor_core>)
target_compile_features(codeeditor PUBLIC cxx_std_20)
target_include_directories(codeeditor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if (HUXERUI_CODEEDITOR_BUILD_LSP)
    if (NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json 3.12 QUIET)
    endif ()
    if (NOT TARGET nlohmann_json::nlohmann_json)
        include(FetchContent)
        if (POLICY CMP0135)
            cmake_policy(SET CMP0135 NEW)
        endif ()
        FetchContent_Declare(nlohmann_json
                URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
                URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa)
        FetchContent_MakeAvailable(nlohmann_json)
    endif ()
    if (CODEEDITOR_PROCESS_SOURCE)
        target_compile_definitions(codeeditor_lsp PRIVATE CODEEDITOR_LSP_STDIO)
    endif ()
    target_link_libraries(codeeditor_lsp PRIVATE nlohmann_json::nlohmann_json)
endif ()

if (ANDROID)
    target_link_libraries(codeeditor PRIVATE log)
endif ()

# Build the Catch2 core, UI, and benchmark suites by default for standalone desktop builds.
set(HUXERUI_CODEEDITOR_DEFAULT_TESTS OFF)
if (NOT CMAKE_CROSSCOMPILING AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(HUXERUI_CODEEDITOR_DEFAULT_TESTS ON)
endif ()
option(HUXERUI_CODEEDITOR_BUILD_TESTS "Build CodeEditor Catch2 test suites" ${HUXERUI_CODEEDITOR_DEFAULT_TESTS})
option(HUXERUI_CODEEDITOR_BUILD_BENCHMARKS "Build CodeEditor Catch2 benchmark suite" ${HUXERUI_CODEEDITOR_DEFAULT_TESTS})
if (HUXERUI_CODEEDITOR_BUILD_TESTS OR HUXERUI_CODEEDITOR_BUILD_BENCHMARKS)
    enable_testing()

    add_library(codeeditor_catch2 STATIC tests/third_party/catch2/src/catch_amalgamated.cpp)
    target_compile_features(codeeditor_catch2 PUBLIC cxx_std_20)
    target_compile_definitions(codeeditor_catch2 PRIVATE CATCH_AMALGAMATED_CUSTOM_MAIN)
    target_include_directories(codeeditor_catch2
            PUBLIC
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/third_party/catch2/include"
            PRIVATE
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/third_party/catch2/include/catch2"
    )
    add_library(Catch2::Catch2 ALIAS codeeditor_catch2)

    if (NOT TARGET HuxerUI::testing)
        if (HUXERUI_HOME)
            find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing
                    PATHS "${HUXERUI_HOME}"
                    NO_DEFAULT_PATH
                    NO_CMAKE_FIND_ROOT_PATH
            )
        else ()
            find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing)
        endif ()
    endif ()
endif ()

if (HUXERUI_CODEEDITOR_BUILD_TESTS)
    add_executable(codeeditor_core_tests
            tests/test_main.cpp
            tests/test_core.cpp
            tests/test_diff_engine.cpp
            tests/test_linked_editing.cpp
            tests/test_interaction.cpp
            tests/test_ime.cpp
            tests/test_editing.cpp
            tests/test_edit_history.cpp
    )
    target_link_libraries(codeeditor_core_tests PRIVATE codeeditor_core Catch2::Catch2)
    add_test(NAME codeeditor_core_tests COMMAND codeeditor_core_tests)

    add_executable(codeeditor_ui_tests
            tests/test_main.cpp
            tests/test_options_validation.cpp
            tests/test_editor_theme.cpp
            tests/test_editor_controller.cpp
            tests/test_text_input_bridge.cpp
            tests/test_ui_interaction.cpp
            tests/test_diff_ui.cpp
    )
    target_include_directories(codeeditor_ui_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(codeeditor_ui_tests PRIVATE codeeditor HuxerUI::testing Catch2::Catch2)
    add_test(NAME codeeditor_ui_tests COMMAND codeeditor_ui_tests)

    if (HUXERUI_CODEEDITOR_BUILD_LSP)
        add_executable(codeeditor_lsp_tests tests/test_main.cpp tests/test_lsp.cpp tests/test_lsp_streams.cpp)
        target_include_directories(codeeditor_lsp_tests PRIVATE src)
        target_link_libraries(codeeditor_lsp_tests PRIVATE HuxerUI::CodeEditorLSP HuxerUI::testing
                Catch2::Catch2 nlohmann_json::nlohmann_json)
        option(HUXERUI_CODEEDITOR_TEST_TCP "Enable TCP LSP tests via Lib-LocalNetwork" OFF)
        if (HUXERUI_CODEEDITOR_TEST_TCP)
            if (TARGET HuxerUI::LocalNetwork)
                huxerui_use_library(codeeditor_lsp_tests TARGET HuxerUI::LocalNetwork)
            else ()
                huxerui_use_library(codeeditor_lsp_tests
                        TARGET HuxerUI::LocalNetwork
                        URL "https://github.com/HuxerUI/Lib-LocalNetwork.git"
                        COMMIT "a48215c82e8bd9ef8cbb0533fbf546efd51f6bf2"
                )
            endif ()
            target_sources(codeeditor_lsp_tests PRIVATE tests/test_lsp_tcp.cpp)
        endif ()
        add_test(NAME codeeditor_lsp_tests COMMAND codeeditor_lsp_tests)
        if (CODEEDITOR_PROCESS_SOURCE)
            target_compile_definitions(codeeditor_lsp_tests PRIVATE CODEEDITOR_LSP_STDIO)
            find_package(Python3 QUIET COMPONENTS Interpreter)
            if (Python3_Interpreter_FOUND)
                target_compile_definitions(codeeditor_lsp_tests PRIVATE
                        CODEEDITOR_PYTHON="${Python3_EXECUTABLE}"
                        CODEEDITOR_LSP_SERVER="${CMAKE_CURRENT_SOURCE_DIR}/tests/lsp_server.py")
            endif ()
            find_program(CODEEDITOR_CLANGD clangd)
            if (CODEEDITOR_CLANGD)
                target_compile_definitions(codeeditor_lsp_tests PRIVATE CODEEDITOR_CLANGD="${CODEEDITOR_CLANGD}")
            endif ()
        endif ()
    endif ()
endif ()

if (HUXERUI_CODEEDITOR_BUILD_BENCHMARKS)
    add_executable(codeeditor_benchmarks
            tests/test_main.cpp
            tests/test_benchmarks.cpp
    )
    target_include_directories(codeeditor_benchmarks PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(codeeditor_benchmarks PRIVATE codeeditor HuxerUI::testing Catch2::Catch2)
endif ()
