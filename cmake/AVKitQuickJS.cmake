include(FetchContent)

function(avkit_fetch_quickjs)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(QJS_ENABLE_INSTALL OFF)
    FetchContent_Declare(avkit_quickjs
            GIT_REPOSITORY https://github.com/quickjs-ng/quickjs.git
            GIT_TAG 10b99693cdc3f37cdf05114bc2d5225de495c4a3
    )
    FetchContent_MakeAvailable(avkit_quickjs)
    set_property(DIRECTORY "${avkit_quickjs_SOURCE_DIR}" PROPERTY EXCLUDE_FROM_ALL TRUE)
endfunction()

if (NOT TARGET qjs)
    avkit_fetch_quickjs()
endif ()
target_link_libraries(huxerui_avkit PRIVATE qjs)
