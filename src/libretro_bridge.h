// SPDX-License-Identifier: GPL-2.0-or-later
//
// What the emulator calls in the libretro core (libretro/libretro.cpp).
// Only used where C_LIBRETRO is set.

#ifndef DOSBOX_LIBRETRO_BRIDGE_H
#define DOSBOX_LIBRETRO_BRIDGE_H

#include <cstdint>
#include <string>

// Gives the frontend its turn: returns at the next retro_run().
void LIBRETRO_Yield();

// Milliseconds of emulated time the current frame still has, taken out of
// the frame's budget; 0 when the frame is done (then yield).
int LIBRETRO_TakeTicks();

// A finished frame, XRGB8888, `pitch` in bytes.
void LIBRETRO_SubmitFrame(const uint32_t* pixels, int width, int height,
                          int pitch);

// The rendered size changed; `pixel_aspect` is width / height of one pixel.
void LIBRETRO_SetRenderSize(int width, int height, double pixel_aspect);

// How long a frame is on the host, in milliseconds (1000 / fps).
double LIBRETRO_FrameMs();

// A setting the frontend's options changed (a property of
// dosbox-staging.conf and its new value), taken once; false when there is
// none.
bool LIBRETRO_TakeSettingChange(std::string& property, std::string& value);

// Where the core keeps dosbox-staging.conf, the mapper file and the like.
std::string LIBRETRO_GetConfigDir();

#endif
