target_sources(huxerui_avkit PRIVATE
        src/ecs/project_scene.cpp
        src/ecs/system/audio_system.cpp
        src/ecs/system/camera_layout_system.cpp
        src/ecs/system/clip_sampling_system.cpp
        src/ecs/system/coverage_system.cpp
        src/ecs/system/face_beauty_system.cpp
        src/ecs/system/scene_systems.cpp
        src/ecs/system/timeline_system.cpp
        src/ecs/system/tracking_system.cpp
        src/ecs/system/transition_system.cpp
        src/ecs/system/video_source_system.cpp
        src/media/asset_analysis.cpp
        src/media/asset_sampling.cpp
        src/media/audio_beats.cpp
        src/media/codec/ffmpeg_codec.cpp
        src/media/codec/lib_media_codec.cpp
        src/media/file_movie.cpp
        src/media/image_asset.cpp
        src/media/timeline.cpp
        src/media/person_motion.cpp
        src/media/timeline_playback.cpp
        src/media/timeline_audio_source.cpp
        src/media/timeline_video_source.cpp
        src/media/video_texture.cpp
)

include("${CMAKE_CURRENT_LIST_DIR}/AVKitFFmpeg.cmake")
target_link_libraries(huxerui_avkit PRIVATE HuxerFFmpeg::avcodec)

if (CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND CMAKE_SYSTEM_NAME MATCHES "^(Windows|Linux|Darwin)$")
    add_executable(avkit_ffmpeg_probe EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/ffmpeg/probe.cpp")
    target_include_directories(avkit_ffmpeg_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(avkit_ffmpeg_probe PRIVATE HuxerUI::AVKit)
    if (WIN32)
        add_custom_command(TARGET avkit_ffmpeg_probe POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                $<TARGET_RUNTIME_DLLS:avkit_ffmpeg_probe> $<TARGET_FILE_DIR:avkit_ffmpeg_probe>
            COMMAND_EXPAND_LISTS VERBATIM
        )
    endif ()
endif ()
