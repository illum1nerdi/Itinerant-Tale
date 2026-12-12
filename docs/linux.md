# Linux and Steam Deck

The desktop runtime builds and runs on Linux (x86_64) from the same CMake
project as Windows and Android. The Android build already covers the POSIX
code paths, so the Linux port needed only one source change (`main_host.cpp`
includes `SDL_syswm.h`, whose Xlib macros clash with the port's enums, on
Windows only).

## Building (development)

The runtime needs **SDL 2.26 or newer** and the test tools need
**Python 3.11 or newer**. Ubuntu 24.04 / Debian 13 / Fedora / Arch ship both:

```sh
sudo apt install build-essential cmake ninja-build git pkg-config \
    libsdl2-dev libgl-dev libvulkan-dev glslang-tools python3 xvfb
git clone --recursive https://github.com/illum1nerdi/Itinerant-Tale.git
cd Itinerant-Tale
git config core.hooksPath .githooks
cmake -S . -B build/game -G Ninja -DPS1RECOMP_BUILD_TESTS=ON
cmake --build build/game
ctest --test-dir build/game -j"$(nproc)"     # unit tests, no disc needed
build/game/ps1recomp/ps1Runtime/ItinerantTale --config configs/vagrant_story.toml
```

**Ubuntu 22.04 (the WSL default)** has SDL 2.0.20 and Python 3.10, so build
SDL from source as the release build does, use GCC 12, and add Python 3.11
for `regress.py`:

```sh
sudo apt install build-essential gcc-12 g++-12 cmake ninja-build git pkg-config \
    libgl-dev libvulkan-dev glslang-tools python3 python3.11 xvfb \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev \
    libxkbcommon-dev libwayland-dev wayland-protocols libpulse-dev libasound2-dev libudev-dev
python3 -I tools/android.py fetch            # SDL 2.32 source -> android/third_party/SDL2
CC=gcc-12 CXX=g++-12 cmake -S . -B build/game -G Ninja -DPS1RECOMP_BUILD_TESTS=ON \
    -DIT_SDL2_SOURCE_DIR="$PWD/android/third_party/SDL2"
cmake --build build/game
python3.11 -I tools/regress.py --cpu interp -j 2
```

CMake stops with this advice if it finds an SDL older than 2.26.

Run the game from the repository root: like the Windows build, it reads
`configs/` and writes `memcards/`, `settings.toml` and `game_assets/` relative
to the working folder. `tools/smoke.py` and `tools/regress.py` use
`build/game/.../ItinerantTale` (no `.exe`) on Linux. Vulkan is used when a
loader and driver are present (`mesa-vulkan-drivers` on Mesa), otherwise
OpenGL 3.3. Under WSL on Ubuntu 22.04, Mesa has no driver for the Windows GPU,
so both run on llvmpipe (CPU rendering): fine for tests, not for playing.

## Packages (`tools/package_release.py linux`)

`docs/releasing.md` has the command. Two packages, same contents:

- **`ItinerantTale-<V>-linux-x86_64.tar.gz`**: a portable folder, like the
  Windows zip. `play.sh` changes to its own folder and starts the game, so
  saves and settings stay in the folder.
- **`ItinerantTale-<V>-linux-x86_64.AppImage`**: one file.
  [`installer/linux/AppRun`](../installer/linux/AppRun) runs the game in a
  writable data folder, `${ITINERANT_TALE_HOME:-~/.local/share/ItinerantTale}`,
  with `DISC/`, `memcards/`, `settings.toml`, `controls.toml` and
  `game_assets/` there, and links to the image's read-only `configs/`,
  `assets/` and `generated/` (refreshed each launch, since the mount path
  changes). It sets `PS1_INSTALL_ROOT` and `PS1_CONTROLS` to that folder.
  Without FUSE, run it with `--appimage-extract-and-run`.
  Under RecompLauncher (`RECOMPLAUNCHER_DATA` set) `AppRun` skips that folder
  and the game keeps everything in the launcher's data folder instead
  (docs/releasing.md, "RecompLauncher").

Portability:

- **SDL2 is built from source** (the same 2.32 release Android uses,
  `tools/android.py fetch`; CMake option `IT_SDL2_SOURCE_DIR`) and shipped as
  `libSDL2-2.0.so.0` beside the executable, found through `RPATH=$ORIGIN`.
  It needs only libc and libm, and loads X11, Wayland, PipeWire, PulseAudio,
  ALSA and udev at run time, whichever the system has.
- **libstdc++ and libgcc are linked statically.** The executable's remaining
  dependencies are glibc and libGL (GLVND), which every desktop has.
- **glibc:** the packages run on the glibc they were built with or newer.
  CI builds on Ubuntu 22.04 (glibc 2.35: Ubuntu 22.04+, Debian 12+,
  Fedora 36+, SteamOS 3, Arch). A package built on a newer distro needs that
  distro's glibc.

## Steam Deck

The Deck runs the same x86_64 package. SteamOS 3 is Arch-based with a newer
glibc, Mesa with RADV (Vulkan) and PipeWire, so nothing extra is needed.

**Install (Desktop Mode):** put the AppImage (or the unpacked tar.gz folder)
in e.g. `~/Games`, then Steam > Games > *Add a Non-Steam Game to My Library*
> Browse, set the file type to "All files", and pick the AppImage or
`play.sh`. Copy the disc image into `~/.local/share/ItinerantTale/DISC/` (or
the folder's `DISC/`), or pick it on the First Boot *Game files* page. Leave
*Compatibility* off: the game is native and needs neither Proton nor a Steam
Linux Runtime.

**What the Deck changes:**

- **Display.** Gaming Mode runs the game inside Gamescope, at 1280x800
  (16:10). The game starts borderless full screen; integer scaling gives
  960x720 (3x), *Scaling: Fit* gives 1067x800. Widescreen modes fill more of
  the 16:10 panel. Checked in Xvfb at 1280x800: the AppImage starts and shows
  First Boot's *Game files* page full screen.
- **Controller.** Steam Input hands SDL a virtual Xbox-style pad (the Deck's
  A/B/X/Y are in the Xbox positions), so the Xbox prompt set is the correct
  one. Use Steam's default *Gamepad* layout; no keyboard is needed in Gaming
  Mode. Rumble goes through SDL as on other pads.
- **Renderer.** Vulkan (RADV) by default, OpenGL as the fallback, as on
  Windows.
- **Files.** Desktop Mode's Dolphin can reach the data folder
  (`~/.local/share` is hidden: Ctrl+H). The AppImage keeps everything in
  the home folder, so SteamOS updates don't touch it.
- **Not yet checked on real hardware:** frame pacing at the Deck's 60 Hz
  (and 40/50 Hz refresh limits), CPU headroom for the interpreter on the
  Deck's Zen 2 cores, suspend/resume, and Steam's own button glyphs. These
  are the ROADMAP's "real Linux hardware" check.
