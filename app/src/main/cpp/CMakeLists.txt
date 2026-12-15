cmake_minimum_required(VERSION 3.22.1)

project("sunxi_tvin")

add_library(
        sunxi_tvin
        SHARED
        tvd_player.cpp
        jni_bridge.cpp
)

find_library(
        log-lib
        log
)

find_library(
        android-lib
        android
)

find_library(
        egl-lib
        EGL
)

find_library(
        gles2-lib
        GLESv2
)

target_link_libraries(
        sunxi_tvin
        ${log-lib}
        ${android-lib}
        ${egl-lib}
        ${gles2-lib}
)
