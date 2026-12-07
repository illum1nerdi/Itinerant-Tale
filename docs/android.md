# Android build

The ROADMAP's "Android build" item. The app is the desktop runtime plus the
locally generated `generated/recompiled_out.cpp`, built with the NDK and run
through SDL's Android glue (`SDLActivity`). The APK carries **no game data**:
the player picks their own disc image on first launch, and everything derived
from it (`game_assets/`, saves, settings) is created on the device.

Never commit an APK, the Android build folders or anything under
`android/third_party/` (all ignored). The APK contains the compiled
recompiled code, so it is game-derived like `recompiled_out.cpp`: keep it on
your own machine and devices, don't publish it. `recompiled_out.cpp` is a translation of
the game's code: it is compiled from the local file only.

## Status

- Boots through First Boot to the title screen on the x86_64 emulator
  (API 35 Google APIs image, `-gpu host`, Vulkan through gfxstream): disc
  picked with the system picker, the dump check passes through the
  descriptor, First Boot, title; a later launch reopens the saved document
  and goes straight to the title. A save fixture loads into the Wine Cellar.
  The guest runs at full speed there (60 VBlanks/s). Not yet tried on an
  arm64 device (the arm64 build compiles and links).
- ABIs: `arm64-v8a` (handhelds) and `x86_64` (the emulator).
- **Presenter: Vulkan only.** The OpenGL presenter is desktop GL 3.3 core;
  a GLES 3 fallback needs its shaders and the 1-5-5-5 texture upload ported.
  Devices without Vulkan 1.0 can't run the app yet.
- Input: SDL's gamepad support works as on desktop; there are no touch
  controls yet (a keyboard or controller is needed).
- Not yet: touch controls, pausing the game while the app is in the
  background, a GLES presenter, .cue sheets from the picker (below). The
  caches keyed on the image's file name (First Boot stills, the dump check)
  see `/proc/self/fd/<n>`: they are rebuilt if the descriptor number changes
  between launches.

## Toolchain (Windows)

Installed once, under `%LOCALAPPDATA%\Android\Sdk` (about 7.5 GB with the
emulator image, plus about 6.5 GB for the AVD's disks):

1. Java 17+ (Temurin 21 works).
2. The SDK command-line tools: unzip `commandlinetools-win-*_latest.zip`
   into `Sdk\cmdline-tools\latest`, then
   ```
   sdkmanager --sdk_root=%LOCALAPPDATA%\Android\Sdk --licenses
   sdkmanager --sdk_root=%LOCALAPPDATA%\Android\Sdk "platform-tools" "platforms;android-35" ^
       "build-tools;35.0.0" "ndk;28.2.13676358" "cmake;3.31.6"
   ```
   For the emulator add `"emulator" "system-images;android-35;google_apis;x86_64"`
   (arm64 images are far too slow on an x86 PC) and create an AVD:
   `avdmanager create avd -n it_x86_64 -k "system-images;android-35;google_apis;x86_64" -d pixel_6`.
   Give it 4 GB of RAM and an 8 GB data partition (`hw.ramSize`,
   `disk.dataPartition.size` in `~/.android/avd/it_x86_64.avd/config.ini`).
3. Gradle 8.11.1 on PATH, or unzipped to `%LOCALAPPDATA%\Android\gradle-8.11.1`
   (the repository has no Gradle wrapper: binaries may only live under `assets/`).

## Building

```
python -I tools/regen.py                       # generated/recompiled_out.cpp, if not already there
python -I tools/android.py fetch               # SDL 2.32.10 source -> android/third_party/SDL2
python -I tools/android.py build               # both ABIs; --abi x86_64 for the emulator only
python -I tools/android.py install
```

`build` runs Gradle (`android/`), which runs CMake through the NDK on
`android/app/CMakeLists.txt`: SDL2 from source, then the repository's own
top-level CMake project. On Android `ps1Runtime` is a shared library
(`libItinerantTale.so`) instead of an executable. Native code is always built
Release (a `-O0` build is far too slow to play), even in the debug APK. The
APK is `android/app/build/outputs/apk/debug/app-debug.apk`.

## How it fits together

- **Entry:** `SDLActivity` loads `libSDL2.so` and `libItinerantTale.so` and
  calls `SDL_main` (`ps1recomp/ps1Runtime/src/platform/android_main.cpp`). It
  forwards stdout/stderr to logcat (tag `ItinerantTale`), makes the app's
  external files folder (`/sdcard/Android/data/io.github.itineranttale/files`)
  the working folder, and runs the desktop `main()` on a thread with a 64 MB
  stack. The game thread gets 64 MB too (`ps1::platform::BigStackThread`):
  bionic gives threads 1 MB.
- **Files:** `ItinerantActivity` unpacks `configs/*.toml` and `assets/icons`
  from the APK into that folder on the first launch after each install, and
  the runtime is started with `--config configs/vagrant_story.toml`. The
  desktop's relative paths then land in app storage: `memcards/`,
  `settings.toml`, `game_assets/`, `bug_reports/`, `last_played.log`. adb can
  read and write them; uninstalling the app removes them.
- **Disc image:** the game-files page shows **Choose disc image...**, which
  opens the system file picker (`ACTION_OPEN_DOCUMENT`). The app takes a
  persistable read permission on the chosen document, opens it, and passes
  `/proc/self/fd/<n>` to the disc readers; the descriptor stays open for the
  life of the process. That path can't be opened again (the storage daemon
  refuses the app's uid for a file it doesn't own), so the readers read it
  through the descriptor itself (`runtime/cdrom/image_stream.h`: `pread`,
  each reader with its own position; desktop keeps plain `std::ifstream`). Each later launch opens the saved URI again and hands
  it to the runtime as `PS1_DISC` (above settings.toml's `[disc] path`, which
  holds the previous run's descriptor path and is only a fallback).
  Images are recognised by content, not by name, so single-file formats work:
  raw `.bin` (single track), `.iso`, `.chd`, `.ecm`, `.pbp`, `.cso`.
  **`.cue`/`.ccd`/`.mds` don't work from the picker:** they name a second file
  next to them, and a picked document grants access to itself only. Pick the
  `.bin` of a single-track dump instead (Vagrant Story is one data track), or
  convert to CHD.
- **Screen:** landscape only, always full screen (`PS1_DISPLAY_MODE` is set
  by the activity; a "windowed" choice is ignored). The Vulkan presenter
  draws upright (identity pre-transform, the compositor rotates) and makes a
  new `VkSurface` when Android destroys the old one (app in the background,
  the file picker in front). The game keeps running while the app is in the
  background.
- **Crashes:** the runtime's POSIX signal handlers write `last_played.log`
  to the files folder, as on Linux. `<execinfo.h>` only exists from API 33,
  so `platform_compat.h` provides `backtrace()` on the unwinder.
- **Lockstep** (`PS1_STEP`, POSIX FIFOs) stays desktop-only.

## Testing on the emulator

```
emulator -avd it_x86_64 -gpu host            # Vulkan through the host GPU
python -I tools/android.py install
adb push "ISO/Vagrant Story (USA).bin" /sdcard/Android/data/io.github.itineranttale/files/test.bin
python -I tools/android.py run --disc /sdcard/Android/data/io.github.itineranttale/files/test.bin --env PS1_SKIP_INTRO=1
python -I tools/android.py shot C:/tmp/android.png
adb logcat -s ItinerantTale
```

`run --disc` sets `PS1_DISC` to a file path (testing only; the player uses the
picker). `--env NAME=value` passes any `PS1_*` variable; `--args` adds
command-line arguments. **Delete the pushed image afterwards**
(`adb shell rm /sdcard/Android/data/io.github.itineranttale/files/test.bin`).
