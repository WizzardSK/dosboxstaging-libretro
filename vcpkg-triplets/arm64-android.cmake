set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Android)
set(VCPKG_CMAKE_SYSTEM_VERSION 24)
set(VCPKG_MAKE_BUILD_TRIPLET "--host=aarch64-linux-android")
set(VCPKG_CMAKE_CONFIGURE_OPTIONS -DANDROID_ABI=arm64-v8a)

# As on Linux: the core draws through SDL's software renderer on the
# off-screen video driver and hands RetroArch the frames, so SDL needs no
# GPU API, audio backend or input devices of its own.
if(PORT STREQUAL "sdl3")
    list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS
        -DSDL_OPENGL=OFF
        -DSDL_OPENGLES=OFF
        -DSDL_VULKAN=OFF
        -DSDL_GPU=OFF
        -DSDL_OPENSLES=OFF
        -DSDL_AAUDIO=OFF
        -DSDL_HIDAPI=OFF
        -DSDL_CAMERA=OFF
        -DSDL_SENSOR=OFF
        -DSDL_OFFSCREEN=ON
        -DSDL_DUMMYVIDEO=ON
        -DSDL_RENDER=ON
    )
endif()
