cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(designer VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

file(GLOB_RECURSE APP_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
list(FILTER APP_SOURCE_FILES EXCLUDE REGEX "/designer_capture_(device|unavailable)\\.cpp$")
if (CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR ANDROID)
    list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/designer_capture_device.cpp")
else ()
    list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/designer_capture_unavailable.cpp")
endif ()
if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    if (WIN32)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/main.cpp")
    elseif (APPLE AND NOT IOS)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/main.cpp")
    elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/main.cpp")
    endif ()
endif ()

huxerui_add_app(designer
        SOURCES
            ${APP_SOURCE_FILES}
        RESOURCES
            resources
        RESOURCE_NAMESPACE
            app
        ${HUXERUI_APP_RESOURCE_OUTPUT_ARGUMENTS}
        BUNDLE_NAME
            "AVKit Designer"
        BUNDLE_IDENTIFIER
            "org.huxerui.lib.avkit.designer"
)

huxerui_configure_project_app(designer)

huxerui_use_library(designer
        TARGET HuxerUI::AVKit
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../.."
)

huxerui_use_library(designer
        TARGET HuxerUI::CodeEditor
        URL "https://github.com/HuxerUI/Lib-CodeEditor.git"
        COMMIT "4e67fd0c33a927f49727f22b90b02862ddd7d3ab"
)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

# Use the SweetLine revision pinned by Lib-CodeEditor for both editor grammars.
get_target_property(CODEEDITOR_SOURCE_DIR HuxerUI::CodeEditor SOURCE_DIR)
set(SWEETLINE_SOURCE_DIR "${CODEEDITOR_SOURCE_DIR}/3dparty/SweetLine")
set(SWEETLINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_ANDROID_JNI OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_WASM_EMBIND OFF CACHE BOOL "" FORCE)
set(SWEETLINE_BUILD_APPLE_FRAMEWORK OFF CACHE BOOL "" FORCE)
include("${CODEEDITOR_SOURCE_DIR}/cmake/CodeEditorVendor.cmake")
codeeditor_add_vendor("${SWEETLINE_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/sweetline")
target_link_libraries(designer PRIVATE SweetLine::sweetline_static)

set(CODE_EDITOR_RESOURCES "${CMAKE_CURRENT_BINARY_DIR}/code-editor-resources")
configure_file("${SWEETLINE_SOURCE_DIR}/syntaxes/javascript.json" "${CODE_EDITOR_RESOURCES}/raw/javascript.json" COPYONLY)
configure_file("${SWEETLINE_SOURCE_DIR}/syntaxes/json-sweetline.json" "${CODE_EDITOR_RESOURCES}/raw/json.json" COPYONLY)
configure_file("${SWEETLINE_SOURCE_DIR}/LICENSE" "${CODE_EDITOR_RESOURCES}/raw/licenses/sweetline.txt" COPYONLY)
foreach (dependency IN ITEMS nlohmann_json oniguruma utfcpp)
    configure_file("${SWEETLINE_SOURCE_DIR}/3dparty/${dependency}/LICENSE"
            "${CODE_EDITOR_RESOURCES}/raw/licenses/${dependency}.txt" COPYONLY)
endforeach ()
huxerui_add_resources(designer ROOT "${CODE_EDITOR_RESOURCES}" NAMESPACE code_editor)

# Ship the suite's example mask sequence and PAG transition with Designer.
set(PREVIEW_ASSETS "${CMAKE_CURRENT_SOURCE_DIR}/../preview/resources/raw")
set(TRANSITION_RESOURCES "${CMAKE_CURRENT_BINARY_DIR}/transition-resources")
configure_file("${PREVIEW_ASSETS}/transitions/crossfade.pag" "${TRANSITION_RESOURCES}/raw/crossfade.pag" COPYONLY)
foreach (frame RANGE 0 7)
    configure_file("${PREVIEW_ASSETS}/masks/wipe_${frame}.png" "${TRANSITION_RESOURCES}/raw/wipe_${frame}.png" COPYONLY)
endforeach ()
huxerui_add_resources(designer ROOT "${TRANSITION_RESOURCES}" NAMESPACE transition_assets)

if (IOS)
    set_property(TARGET designer APPEND PROPERTY HUXERUI_LIBRARIES
            SweetEditor::sweeteditor_static
            SweetLine::sweetline_static
    )
endif ()

if (WIN32)
    add_custom_command(TARGET designer POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:designer> $<TARGET_FILE_DIR:designer>
            COMMAND_EXPAND_LISTS VERBATIM)
endif ()
