cmake_minimum_required(VERSION 3.20)

# Set the deployment target before CMake initializes the Apple toolchain.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(codeeditor VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

file(GLOB_RECURSE CODEEDITOR_UI_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/codeeditor/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/codeeditor/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/codeeditor/*.cxx"
)

huxerui_add_library(codeeditor
        SOURCES
            ${CODEEDITOR_UI_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::CodeEditor ALIAS codeeditor)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

file(GLOB_RECURSE CODEEDITOR_CORE_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cxx"
)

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
if (WIN32)
    target_compile_definitions(codeeditor_core PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif ()

target_sources(codeeditor PRIVATE $<TARGET_OBJECTS:codeeditor_core>)
target_compile_features(codeeditor PUBLIC cxx_std_20)
target_include_directories(codeeditor PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if (WIN32)
    target_compile_definitions(codeeditor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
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

    add_library(codeeditor_catch2 STATIC
            tests/third_party/catch2/src/catch_amalgamated.cpp
    )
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
    # 1) Headless core unit tests (Catch2)
    add_executable(codeeditor_core_tests
            tests/test_main.cpp
            tests/test_core.cpp
            tests/test_diff_engine.cpp
            tests/test_linked_editing.cpp
            tests/test_interaction.cpp
            tests/test_ime.cpp
            tests/test_editing.cpp
    )
    target_compile_features(codeeditor_core_tests PRIVATE cxx_std_20)
    if (WIN32)
        target_compile_definitions(codeeditor_core_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif ()
    target_include_directories(codeeditor_core_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(codeeditor_core_tests
            PRIVATE
                codeeditor_core
                Catch2::Catch2
    )
    add_test(NAME codeeditor_core_tests COMMAND codeeditor_core_tests)

    # 2) HuxerUI windowless UI & controller integration tests (Catch2 + HuxerUI::testing)
    add_executable(codeeditor_ui_tests
            tests/test_main.cpp
            tests/test_options_validation.cpp
            tests/test_editor_theme.cpp
            tests/test_editor_controller.cpp
            tests/test_text_input_bridge.cpp
            tests/test_ui_interaction.cpp
            tests/test_diff_ui.cpp
    )
    target_compile_features(codeeditor_ui_tests PRIVATE cxx_std_20)
    if (WIN32)
        target_compile_definitions(codeeditor_ui_tests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif ()
    target_include_directories(codeeditor_ui_tests PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(codeeditor_ui_tests
            PRIVATE
                codeeditor
                HuxerUI::testing
                Catch2::Catch2
    )
    add_test(NAME codeeditor_ui_tests COMMAND codeeditor_ui_tests)
endif ()

if (HUXERUI_CODEEDITOR_BUILD_BENCHMARKS)
    # 3) Catch2 v3 BENCHMARK performance suite (Core + HuxerUI windowless UI)
    add_executable(codeeditor_benchmarks
            tests/test_main.cpp
            tests/test_benchmarks.cpp
    )
    target_compile_features(codeeditor_benchmarks PRIVATE cxx_std_20)
    if (WIN32)
        target_compile_definitions(codeeditor_benchmarks PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif ()
    target_include_directories(codeeditor_benchmarks PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_link_libraries(codeeditor_benchmarks
            PRIVATE
                codeeditor
                HuxerUI::testing
                Catch2::Catch2
    )
endif ()
