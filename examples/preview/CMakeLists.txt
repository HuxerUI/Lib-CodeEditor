cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(example_codeeditor VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")
if (WIN32)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cpp")
elseif (APPLE AND NOT IOS)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cpp")
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cpp")
endif ()
list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})

huxerui_add_app(example_codeeditor
        SOURCES
            ${APP_SOURCE_FILES}
        BUNDLE_NAME
            "CodeEditor Preview"
        BUNDLE_IDENTIFIER
            "org.huxerui.lib.codeeditor.preview"
)
huxerui_add_resources(example_codeeditor
        ROOT resources
        NAMESPACE app
)

huxerui_configure_project_app(example_codeeditor)

set(PREVIEW_EDITOR_TARGET HuxerUI::CodeEditor)
if (WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Linux|Darwin)$")
    option(HUXERUI_CODEEDITOR_BUILD_LSP "Build the desktop language server example" ON)
    if (HUXERUI_CODEEDITOR_BUILD_LSP AND (NOT DEFINED HUXERUI_CODEEDITOR_LSP_STDIO OR HUXERUI_CODEEDITOR_LSP_STDIO))
        set(PREVIEW_EDITOR_TARGET HuxerUI::CodeEditorLSP)
    endif ()
endif ()
huxerui_use_library(example_codeeditor
        TARGET ${PREVIEW_EDITOR_TARGET}
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

if (PREVIEW_EDITOR_TARGET STREQUAL "HuxerUI::CodeEditorLSP")
    target_compile_definitions(example_codeeditor PRIVATE CODEEDITOR_PREVIEW_LSP)
endif ()

# SweetLine provides syntax highlighting for the preview app.
set(SWEETLINE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_ANDROID_JNI OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_WASM_EMBIND OFF CACHE BOOL "" FORCE)

include(FetchContent)
FetchContent_Declare(sweetline
        GIT_REPOSITORY https://github.com/FinalScave/SweetLine.git
        GIT_TAG 0d0868064a4571406db9f5d4fd640dd27ce61b6b # 2.0.0
        EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(sweetline)
target_link_libraries(example_codeeditor PRIVATE SweetLine::sweetline_static)

if (WIN32)
    target_compile_definitions(example_codeeditor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

if (HUXERUI_CODEEDITOR_BUILD_TESTS AND PREVIEW_EDITOR_TARGET STREQUAL "HuxerUI::CodeEditorLSP")
    find_program(CODEEDITOR_CLANGD clangd)
    if (CODEEDITOR_CLANGD)
        enable_testing()
        if (NOT TARGET HuxerUI::testing)
            find_package(HuxerUI CONFIG REQUIRED COMPONENTS testing)
        endif ()
        add_executable(codeeditor_preview_tests tests/lsp_demo.cpp
                src/app.cpp src/demo_samples.cpp src/lsp_demo.cpp src/sweetline_provider.cpp)
        huxerui_enable_codegen(codeeditor_preview_tests)
        target_link_libraries(codeeditor_preview_tests PRIVATE HuxerUI::CodeEditorLSP SweetLine::sweetline_static HuxerUI::testing)
        target_include_directories(codeeditor_preview_tests PRIVATE "$<TARGET_PROPERTY:example_codeeditor,INCLUDE_DIRECTORIES>")
        target_compile_definitions(codeeditor_preview_tests PRIVATE CODEEDITOR_PREVIEW_LSP
                CODEEDITOR_PREVIEW_TEST_DIR="${CMAKE_CURRENT_BINARY_DIR}/test-settings"
                CODEEDITOR_PREVIEW_RESOURCES="$<TARGET_FILE_DIR:example_codeeditor>/example_codeeditor.resources"
                CODEEDITOR_CLANGD="${CODEEDITOR_CLANGD}")
        target_compile_options(codeeditor_preview_tests PRIVATE "$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")
        add_dependencies(codeeditor_preview_tests example_codeeditor)
        add_test(NAME codeeditor.preview COMMAND codeeditor_preview_tests)
        set_tests_properties(codeeditor.preview PROPERTIES TIMEOUT 60)
    endif ()
endif ()
