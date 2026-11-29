add_library(avkit_media STATIC
        src/ecs/project_scene.cpp
        src/ecs/system/audio_system.cpp
        src/ecs/system/camera_layout_system.cpp
        src/ecs/system/clip_sampling_system.cpp
        src/ecs/system/coverage_system.cpp
        src/ecs/system/scene_systems.cpp
        src/ecs/system/timeline_system.cpp
        src/ecs/system/tracking_system.cpp
        src/ecs/system/transition_system.cpp
        src/ecs/system/video_source_system.cpp
        src/media/asset_sampling.cpp
        src/media/codec/lib_media_codec.cpp
        src/media/file_movie.cpp
        src/media/image_asset.cpp
        src/media/timeline.cpp
        src/media/timeline_playback.cpp
        src/media/timeline_audio_source.cpp
        src/media/timeline_video_source.cpp
        src/media/video_texture.cpp
)
add_library(AVKit::Media ALIAS avkit_media)
target_include_directories(avkit_media PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(avkit_media PUBLIC AVKit::Core)
set_target_properties(avkit_media PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

if (NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
    target_link_libraries(avkit_media PRIVATE Threads::Threads)
endif ()

include("${CMAKE_CURRENT_LIST_DIR}/AVKitFFmpeg.cmake")
add_library(avkit_ffmpeg STATIC src/media/codec/ffmpeg_codec.cpp)
add_library(AVKit::FFmpeg ALIAS avkit_ffmpeg)
target_include_directories(avkit_ffmpeg PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(avkit_ffmpeg PUBLIC AVKit::Media PRIVATE HuxerFFmpeg::avcodec)
set_target_properties(avkit_ffmpeg PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

if (CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux|Darwin)$")
    add_executable(avkit_ffmpeg_probe EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/ffmpeg/probe.cpp")
    target_link_libraries(avkit_ffmpeg_probe PRIVATE AVKit::FFmpeg)
    if (WIN32)
        add_custom_command(TARGET avkit_ffmpeg_probe POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:avkit_ffmpeg_probe> $<TARGET_FILE_DIR:avkit_ffmpeg_probe>
            COMMAND_EXPAND_LISTS VERBATIM
        )
    endif ()
endif ()
