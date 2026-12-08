# Android build

The ROADMAP's "Android build" item. The app is the desktop runtime built with
the NDK and run through SDL's Android glue (`SDLActivity`), in two flavours:

- **`interp`** (the default, the shippable shape): the runtime with the
  recompiled code's stub (`PS1RECOMP_USE_STUB=ON`). The cached interpreter
  (docs/notes/interpreter.md) runs the game from the player's disc, so the
  APK contains **no game code**; `PS1_CPU=recomp` is ignored there.
  `tools/android.py check-no-game-code` checks it: no translated function's
  name (`func_XXXXXXXX`, `overlay_NAME__XXXXXXXX`) in the stripped or the
  unstripped library, and its size next to the recomp flavour's.
- **`recomp`** (development): the runtime plus the locally generated
  `generated/recompiled_out.cpp`. That APK contains the compiled translation
  of the game's code, so it is game-derived like `recompiled_out.cpp`: keep
  it on your own machine and devices, never publish it.

Both carry **no game data**: the player picks their own disc image on first
launch, and everything derived from it (`game_assets/`, saves, settings) is
created on the device. Both have the same application id (installing one
replaces the other; the app's data stays).

Never commit an APK, the Android build folders or anything under
`android/third_party/` (all ignored).

## Status

- Boots through First Boot to the title screen on the x86_64 emulator
  (API 35 Google APIs image, `-gpu host`, Vulkan through gfxstream): disc
  picked with the system picker, the dump check passes through the
  descriptor, First Boot, title; a later launch reopens the saved document
  and goes straight to the title. A save fixture loads into the Wine Cellar.
  Both flavours run at full speed there (60 VBlanks/s). Not yet tried on an
  arm64 device (the arm64 build compiles and links).
- ABIs: `arm64-v8a` (handhelds) and `x86_64` (the emulator).
- **Presenter: Vulkan, with GLES 3.0 as the fallback.** The OpenGL
  presenter also builds against GLES 3.0 (`PS1_GLES`): the same screen
  filters and video signals (`#version 300 es`, highp), the N x internal
  resolution, widescreen, the OSD and host menus. VRAM's 1-5-5-5 pixels are
  reordered to 5-5-5-1 on upload (GLES has no REV type). It is used when
  Vulkan fails to start; `PS1_PRESENTER=gles` (or `PS1_RENDERER`, or
  `--renderer gles`) forces it. On the emulator it matches the Vulkan picture
  (2x, CRT, 16:9: identical but for Ashley's idle animation).
- Input: SDL's gamepad support works as on desktop, and on-screen touch
  buttons (below) are shown while no gamepad is connected. The button
  prompts show gamepad (PlayStation-shaped) icons, never keyboard keys;
  Android's Back acts as the menus' Back.
- Fast forward: 2x, 3x or 4x (default 4x; the desktop also offers 8x).
- The caches keyed on the image's file name
  (First Boot stills, the dump check) see `/proc/self/fd/<n>`: they are
  rebuilt if the descriptor number changes between launches.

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
python -I tools/android.py fetch               # SDL 2.32.10 source -> android/third_party/SDL2
python -I tools/android.py build               # interp flavour, both ABIs; --abi x86_64 for the emulator only
python -I tools/android.py check-no-game-code  # the interp APK has no recompiled code
python -I tools/android.py install
# development flavour, with the recompiled code:
python -I tools/regen.py                       # generated/recompiled_out.cpp, if not already there
python -I tools/android.py build --flavor recomp && python -I tools/android.py install --flavor recomp
```

`build` runs Gradle (`android/`), which runs CMake through the NDK on
`android/app/CMakeLists.txt`: SDL2 from source, then the repository's own
top-level CMake project. On Android `ps1Runtime` is a shared library
(`libItinerantTale.so`) instead of an executable. Native code is always built
Release (a `-O0` build is far too slow to play), even in the debug APK. The
APK is `android/app/build/outputs/apk/<flavour>/debug/app-<flavour>-debug.apk`.
The interpreter's metadata (`generated/vagrant_story_recomp.toml`: addresses
and names only) is packed with the configs.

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
- **Disc image:** the game-files page shows only **Choose disc image...**
  and Quit (no folder browser, no DISC-folder text), which opens the system
  file picker (`ACTION_OPEN_DOCUMENT`). The app takes a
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
  **`.cue` sheets** name other files, and a picked document grants access to
  itself only: after a `.cue` is picked the app asks for its folder
  (`ACTION_OPEN_DOCUMENT_TREE`, starting at the sheet; persisted), opens each
  file a FILE line names from there (by name, ignoring case and folders), and
  gives the game a copy of the sheet, `picked_disc.cue` in the files folder,
  whose FILE lines name `/proc/self/fd/<n>`. Later launches redo that from
  the saved grants; a later `.cue` in an already granted folder needs no
  second pick. Multi-file BIN/CUE dumps work. `.ccd`/`.mds` still don't
  (pick their image file, or convert to CHD).
- **Screen:** landscape only, always full screen (`PS1_DISPLAY_MODE` is set
  by the activity; a "windowed" choice is ignored, and neither First Boot's
  first page nor Settings > Video offers one). The Vulkan presenter
  draws upright (identity pre-transform, the compositor rotates) and makes a
  new `VkSurface` when Android destroys the old one (app in the background,
  the file picker in front). With GLES, SDL's event pump drops and remakes
  the EGL surface and makes the context current again; the presenter
  remakes its GL objects if the context itself was replaced.
- **Background:** home, an app switch or the screen going off pause the game:
  SDL's `SDL_APP_WILLENTERBACKGROUND` (seen by an event watch as it is
  queued) holds the game thread at its next VBlank and the audio callback
  plays silence; SDL pauses the audio device and blocks the event loop until
  the app is back. `SDL_APP_DIDENTERFOREGROUND` lets go. The VBlank schedule
  and the CD's slices drop the time away (their resync), so the game carries
  on where it was, without a catch-up sprint or a burst of queued sound.
- **Touch controls** (`TouchControls.java`, a View over SDL's surface): d-pad
  (diagonals), the four face buttons (a finger between two presses both),
  L1/L2/R1/R2, Select, Start and a hold-to-fast-forward `>>`; multi-touch,
  fingers can slide between buttons. Original art: plain shapes and the
  system font, drawn into a bitmap at the game's pixel size (screen height /
  240) and scaled up unfiltered. In landscape they sit in the columns beside
  the picture (4:3, or the widescreen aspect, passed from the runtime); in a narrow
  column they shrink to fit (down to 55 %), and only with almost no column
  (picture as wide as the screen) do they overlap its edges. The view hands the held buttons to the runtime
  (`nativeTouchButtons`: PS1 pad bits), which feeds them to the pad as their
  own source (`HeldButtons::Touch`) and to the host menus as a gamepad's.
  Hidden while a gamepad is connected (`InputManager` listener). Settings >
  Gameplay (Android only): **Touch buttons** On/Off and **Touch opacity**
  (10-100 %), saved as settings.toml `[touch] enabled` / `opacity`.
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
picker). Guest speed: `--env PS1_INTERP_STATS=1` prints the interpreter's MIPS
rate every 5 s, and `--env PS1_FF_SPEED=4 PS1_INPUT_SCRIPT=...` with `ff`
holds fast forward. `--env NAME=value` passes any `PS1_*` variable; `--args` adds
command-line arguments. **Delete the pushed image afterwards**
(`adb shell rm /sdcard/Android/data/io.github.itineranttale/files/test.bin`).
