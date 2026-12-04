cmake_minimum_required(VERSION 3.21)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(av_kit VERSION 1.0.0 LANGUAGES NONE)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

huxerui_add_library(huxerui_avkit
        SOURCES
            src/avkit.cpp
        RESOURCES
            resources
        RESOURCE_NAMESPACE
            huxerui_avkit
)

add_library(HuxerUI::AVKit ALIAS huxerui_avkit)

set(AVKIT_LIB_MEDIA_SOURCE_DIR "" CACHE PATH "Optional Lib-Media source checkout")
if (TARGET HuxerUI::Media)
    huxerui_use_library(huxerui_avkit PUBLIC TARGET HuxerUI::Media)
elseif (AVKIT_LIB_MEDIA_SOURCE_DIR)
    huxerui_use_library(huxerui_avkit PUBLIC TARGET HuxerUI::Media PATH "${AVKIT_LIB_MEDIA_SOURCE_DIR}")
else ()
    huxerui_use_library(huxerui_avkit PUBLIC
            TARGET HuxerUI::Media
            URL "https://github.com/HuxerUI/Lib-Media.git"
            COMMIT "d9107c68da0b5f022065df20eec43ea5a621d784"
    )
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR ANDROID OR HUXERUI_LIBRARY_GRAPH_ONLY)
    if (TARGET HuxerUI::AudioCapture)
        huxerui_use_library(huxerui_avkit PUBLIC TARGET HuxerUI::AudioCapture)
    else ()
        huxerui_use_library(huxerui_avkit PUBLIC
                TARGET HuxerUI::AudioCapture
                URL "https://github.com/HuxerUI/Lib-AudioCapture.git"
                COMMIT "94a5962c56ba1adbb6bebb1ab4bceb1e090627bc"
        )
    endif ()
    if (TARGET HuxerUI::Camera)
        huxerui_use_library(huxerui_avkit PUBLIC TARGET HuxerUI::Camera)
    else ()
        huxerui_use_library(huxerui_avkit PUBLIC
                TARGET HuxerUI::Camera
                URL "https://github.com/HuxerUI/Lib-Camera.git"
                COMMIT "e20e2fa7a26fdc59ff31f1c50fce641427cbc233"
        )
    endif ()
endif ()

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_compile_features(huxerui_avkit PUBLIC cxx_std_20)
target_include_directories(huxerui_avkit
        PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>" "$<INSTALL_INTERFACE:include>"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_sources(huxerui_avkit PRIVATE
        src/analysis/tracking.cpp
        src/ecs/decoded_image_cache.cpp
        src/ecs/scene.cpp
        src/ecs/system/layer_timing_system.cpp
        src/ecs/system/pag_system.cpp
        src/ecs/system/script_system.cpp
        src/ecs/system/spatial_system.cpp
        src/project/project.cpp
        src/project/project_io.cpp
        src/project/resource_catalog.cpp
        src/project/scene_template.cpp
        src/project/template_json.cpp
        src/project/effect_resources.cpp
        src/media/image_decode.cpp
        src/render/image_pixels.cpp
        src/render/thumbnail_source.cpp
        src/render/timeline_renderer.cpp
        src/render/timeline_preview.cpp
        src/script/js_binding.cpp
)

if (TARGET HuxerUI::huxerui_static)
    set(avkit_sdk_target HuxerUI::huxerui_static)
else ()
    set(avkit_sdk_target HuxerUI::huxerui)
endif ()
target_include_directories(huxerui_avkit SYSTEM PUBLIC
        "$<TARGET_PROPERTY:${avkit_sdk_target},INTERFACE_INCLUDE_DIRECTORIES>"
)

if (NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
    target_link_libraries(huxerui_avkit PRIVATE Threads::Threads)
endif ()

include(cmake/AVKitEntityX.cmake)
include(cmake/AVKitBgfx.cmake)
include(cmake/AVKitMedia.cmake)
include(cmake/AVKitNCNN.cmake)
include(cmake/AVKitPAG.cmake)
include(cmake/AVKitQuickJS.cmake)

include(FetchContent)
if (POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif ()
FetchContent_Declare(avkit_template_json
    URL "https://codeload.github.com/nlohmann/json/tar.gz/65ee68451d8eb2b5f3a30b410476ab83deb3289b"
    URL_HASH SHA256=13ef31d691947940a08909f8e0772f1d7d68e5da1678ee812a49c4bb0c996b2f
    SOURCE_SUBDIR single_include
)
FetchContent_MakeAvailable(avkit_template_json)
target_include_directories(huxerui_avkit SYSTEM PRIVATE "${avkit_template_json_SOURCE_DIR}/single_include")

if (IOS)
    # The HuxerUI iOS archive force-loads AVKit. Xcode links its third-party archives normally.
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/huxerui-ios/avkit-link-$<CONFIG>.rsp" CONTENT [=[
"$<TARGET_FILE:avkit_entityx>"
"$<TARGET_FILE:bgfx>"
"$<TARGET_FILE:bimg_decode>"
"$<TARGET_FILE:bimg>"
"$<TARGET_FILE:bx>"
"$<TARGET_FILE:ncnn>"
"$<TARGET_FILE:qjs>"
"$<TARGET_FILE:HuxerPAG::pag>"
"$<TARGET_FILE:HuxerFFmpeg::avcodec>"
"$<TARGET_FILE:HuxerFFmpeg::swresample>"
"$<TARGET_FILE:HuxerFFmpeg::avutil>"
"$<TARGET_FILE:HuxerFFmpeg::x264>"
"$<TARGET_FILE:HuxerFFmpeg::dav1d>"
-liconv
-lm
-framework OpenGLES
-framework IOKit
-framework Accelerate
-framework CoreMedia
-framework VideoToolbox
]=])
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_sources(huxerui_avkit PRIVATE platform/macos/src/render_iteration.mm)
endif ()

if (CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR ANDROID)
    target_sources(huxerui_avkit PRIVATE src/capture/capture_effects.cpp)
endif ()
