set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Linux)

# The core draws through SDL's software renderer on the off-screen video driver
# and hands RetroArch the frames; it needs no window system, GPU API or audio
# backend of its own, and a core must not link X11 or Wayland.
if(PORT STREQUAL "sdl3")
    set(VCPKG_CMAKE_CONFIGURE_OPTIONS
        -DSDL_X11=OFF
        -DSDL_WAYLAND=OFF
        -DSDL_KMSDRM=OFF
        -DSDL_OPENGL=OFF
        -DSDL_OPENGLES=OFF
        -DSDL_VULKAN=OFF
        -DSDL_GPU=OFF
        -DSDL_ALSA=OFF
        -DSDL_PULSEAUDIO=OFF
        -DSDL_PIPEWIRE=OFF
        -DSDL_JACK=OFF
        -DSDL_SNDIO=OFF
        -DSDL_DBUS=OFF
        -DSDL_IBUS=OFF
        -DSDL_LIBUDEV=OFF
        -DSDL_HIDAPI=OFF
        -DSDL_CAMERA=OFF
        -DSDL_OFFSCREEN=ON
        -DSDL_DUMMYVIDEO=ON
        -DSDL_RENDER=ON
    )
endif()
