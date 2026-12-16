# DOSBox Staging libretro core

[DOSBox Staging](https://www.dosbox-staging.org/) as a libretro core: the DOS emulator runs inside RetroArch and other libretro frontends.

This is a fork of [dosbox-staging/dosbox-staging](https://github.com/dosbox-staging/dosbox-staging). The branch `libretro` keeps DOSBox Staging as it is and adds the core on top. The emulation, its settings and its config file are DOSBox Staging's own.

**Upstream:** DOSBox Staging 0.84.0-alpha, `main` at 59ea9c992, merged on 16 December 2026 (`upstream.version`). RetroArch shows the core's version as `0.84.0-alpha 59ea9c9 (libretro core <commit>)`.

The core is in an early state: it builds, but has not been tested on many games yet.

## Content

- A DOS program (`.exe`, `.com`, `.bat`): its folder is mounted as `C:` and the program is started.
- A folder: mounted as `C:`.
- Files go through RetroArch's virtual file system (VFS) when RetroArch offers it: a mounted folder's files and directories, the content path and ZIP content, so Android's storage access framework paths work too. File dates and the read-only attribute need VFS v5; otherwise files show a fixed date.
- A ZIP file: unpacked once into `DOSBox-staging/<name of the zip>` in RetroArch's save directory (into `<name of the zip>` when RetroArch already sorts saves into a `DOSBox-staging` folder), where what the game writes stays, and that folder mounted as `C:`. When the top of the archive has a single program, it is started; otherwise DOS waits at `C:\>`.
- A DOSBox config file (`.conf`): loaded as DOSBox Staging loads one given with `--conf`, including its `[autoexec]` section.
- No content: DOSBox Staging starts at the `Z:\>` prompt.

## Controls

- The keyboard is the DOS keyboard. Use RetroArch's Game Focus (Scroll Lock by default) so that RetroArch's hotkeys don't take the keys.
- The mouse is the DOS mouse (movement and the left, right and middle buttons).
- The gamepad of port 1 is the PC's game port joystick, with four axes and four buttons: the left stick or the D-pad is the joystick, the right stick the second stick (rudder, throttle), B and A buttons 1 and 2, Y and X buttons 3 and 4. Core option Gamepad = Keyboard makes it press keys instead, for games played on the keyboard: the D-pad or left stick the arrow keys, A Enter, B Space, Y Ctrl, X Alt, L Shift, R Tab, Select Esc, Start Enter.

## System files

DOSBox Staging needs its resources (character mappings, code pages, keyboard layouts, translations) in `DOSBox-staging` in RetroArch's system directory: copy the contents of `resources/` there, or unpack the `dosbox_staging_libretro-system` artifact of the CI build into the system directory. Without them DOS's box-drawing characters show as question marks.

## Configuration

The core keeps DOSBox Staging's files (`dosbox-staging.conf`, the mapper file and so on) in `DOSBox-staging` in RetroArch's system directory. The config file is created on the first start with DOSBox Staging's defaults. Edit it to change the emulated machine, CPU cycles, sound cards and the rest, as described in the [DOSBox Staging manual](https://www.dosbox-staging.org/manual/).

Picture and sound go to RetroArch: DOSBox Staging's own window, OpenGL shaders and audio output settings have no effect. Use RetroArch's shaders and video settings instead.

## Core options

The core's options set DOSBox Staging's own settings and take the place of those in `dosbox-staging.conf`; each can be set to "Config file" to leave the config file's value.

- System: machine (graphics adapter), memory size
- CPU: cycles (Max or a fixed speed), core, CPU type
- Sound: Sound Blaster type, OPL mode, Gravis UltraSound, MIDI device, MPU-401, PC speaker, Tandy sound, reverb, chorus, crossfeed
- DOS: XMS, EMS, UMB
- Input: Gamepad (Joystick or Keyboard)

CPU Cycles applies at once. The others apply when the content is restarted, as DOSBox Staging changes them only at start or at the DOS prompt.

Max cycles works as in DOSBox Pure: the core measures how long the host takes to emulate a frame and scales the cycles so that the emulation fills three quarters of the frame's time, leaving the rest to the frontend.

## Save states

Save states, and so run-ahead and rewind, hold the whole machine: CPU, memory, the chipset, video, the sound devices (Sound Blaster, OPL, Gravis UltraSound, PC speaker, Tandy, CMS, MPU-401 and the MIDI device's channels, replayed after a load) and DOS with its open files and CD audio. A state loads into the same build of the core, with the same machine settings and while the same program runs as when it was saved; otherwise RetroArch shows why it is not loaded. With a device that cannot be saved yet (PS/1 audio, the LPT DACs, Innovation SSI-2001, IBM Music Feature, ReelMagic) the core refuses to save and names it.

## How it works

The emulator runs on a coroutine of the frontend's thread. Each frame RetroArch runs, DOSBox Staging emulates that frame's worth of time and then hands control back. Frames come from DOSBox Staging's software renderer, drawn off screen, and the sound from its mixer.

The libretro parts are in `libretro/` (the core and its build dependencies) and in the places marked `C_LIBRETRO` in `src/`.

## Platforms

| Platform | State |
| --- | --- |
| Linux x86_64 | GitHub Actions, buildbot (.gitlab-ci.yml) |
| Linux arm64 | GitHub Actions, buildbot (.gitlab-ci.yml) |
| Windows x64 | GitHub Actions (Visual Studio 2026, clang-cl) |
| macOS arm64, x86_64 | GitHub Actions (Xcode) |
| Android arm64-v8a | GitHub Actions (NDK) |

## Building

The core is built with CMake and vcpkg, like DOSBox Staging itself, with the dependency list in `vcpkg.json` and the triplets in `vcpkg-triplets` (static libraries, SDL without any window system or audio backend):

```
cmake --preset release-linux-vcpkg -DOPT_LIBRETRO=ON \
  -DVCPKG_TARGET_TRIPLET=x64-linux
cmake --build --preset release-linux-vcpkg --target dosbox
```

The core is `build/release-linux/dosbox_staging_libretro.so`. `.github/workflows/libretro.yml` builds it on GitHub Actions.

## Not done yet

- Save states of PS/1 audio, the LPT DACs, Innovation SSI-2001, IBM Music Feature and ReelMagic
- Disk and CD images (IMGMOUNT, BOOT) are still read from the host directly, not through RetroArch's VFS
- Platforms other than those above

## License

DOSBox Staging is licensed under the GNU General Public License, version 2 or later, and so is this core. See [LICENSE](LICENSE).
