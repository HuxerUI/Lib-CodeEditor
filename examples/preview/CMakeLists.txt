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

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (WIN32)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (APPLE AND NOT IOS)
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB APP_PLATFORM_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/*.cxx"
    )
    list(APPEND APP_SOURCE_FILES ${APP_PLATFORM_SOURCE_FILES})
endif ()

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

huxerui_use_library(example_codeeditor
        TARGET HuxerUI::CodeEditor
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

# SweetLine provides optional syntax highlighting in the preview via FetchContent.
set(SWEETLINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_ANDROID_JNI OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_WASM_EMBIND OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_APPLE_FRAMEWORK OFF CACHE BOOL "" FORCE)
set(CODEEDITOR_SWEETLINE_GIT_REPOSITORY "https://github.com/FinalScave/SweetLine.git"
        CACHE STRING "Git repository for SweetLine fetched by the preview app")
set(CODEEDITOR_SWEETLINE_GIT_TAG "31a5fe3f8411aada3324d1388312b1581d284ac9"
        CACHE STRING "Git tag or commit for SweetLine fetched by the preview app")

include(FetchContent)
set(_sweetline_fetch_args
        GIT_REPOSITORY "${CODEEDITOR_SWEETLINE_GIT_REPOSITORY}"
        GIT_TAG "${CODEEDITOR_SWEETLINE_GIT_TAG}"
)
if (NOT CODEEDITOR_SWEETLINE_GIT_TAG MATCHES "^[0-9a-fA-F]{40}$")
    list(APPEND _sweetline_fetch_args GIT_SHALLOW TRUE)
endif ()
if (CMAKE_VERSION VERSION_GREATER_EQUAL "3.28")
    list(APPEND _sweetline_fetch_args EXCLUDE_FROM_ALL)
endif ()
if (CMAKE_HOST_WIN32 AND NOT MSVC)
    list(APPEND _sweetline_fetch_args
            PATCH_COMMAND "${CMAKE_COMMAND}" -E copy
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/SweetLineMergeStaticLibStub.cmake"
            "cmake/MergeStaticLib.cmake"
    )
endif ()
FetchContent_Declare(sweetline ${_sweetline_fetch_args})
FetchContent_MakeAvailable(sweetline)
target_link_libraries(example_codeeditor PRIVATE SweetLine::sweetline_static)

if (WIN32)
    target_compile_definitions(example_codeeditor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()
if (IOS)
    # The SDK combines the app and its registered libraries into one Xcode archive.
    set_property(TARGET example_codeeditor APPEND PROPERTY HUXERUI_LIBRARIES
            SweetLine::sweetline_static
    )
endif ()
