# Releasing

Public releases are files attached to a GitHub Release: a Windows package
(portable zip only: no installer, the user's decision 2026-12-12, since
RecompLauncher never runs installers), an Android APK, and a Linux
package (portable tar.gz, and an AppImage; docs/linux.md). All run the
game through the **cached interpreter** from the player's own disc image. No
game code and no game data is inside either (the user's decision, ROADMAP
"Public releases").

## The legal rules

- A translation of Square Enix's code (the old `generated/recompiled_out.cpp`)
  is game-derived and **must never be published**. Every build now links the
  stub instead (the recompiler is archived at tag
  `archive/recompiler-2026-12-08`), so desktop builds are interpreter-only; Android
  is a single interpreter build. Do not ship
  anything built from an old checkout with `recompiled_out.cpp` present.
- Nothing from the disc goes in a package: no disc images, `extracted/`,
  `game_assets/`, saves, or recompiled code. `package_release.py` refuses to
  zip a package containing a disc/overlay/save extension or `SLUS_010.40`.
- Release files live under `dist/` (git-ignored) and on GitHub Releases, never
  in the git tree. Never commit a keystore.
- The packages are GPL-3.0-or-later: they carry the licence, `THIRD_PARTY.md`
  and a pointer to the source (the repository, at the release tag). The
  bundled MinGW DLLs (SDL2: zlib, libwinpthread: MIT) are listed in
  `LICENSES/BUNDLED_DLLS.txt`.
- `assets/` is original or AI-generated only (its `MANIFEST.toml` logs each).
  `generated/vagrant_story_recomp.toml` is addresses, sizes and names only.

## Checks (`tools/check_no_game_code.py`)

Run on every artifact, by `package_release.py` automatically:

1. **Symbol scan** (always, also in CI). The recompiler names every
   translated function `func_XXXXXXXX` / `overlay_NAME__XXXXXXXX`. The
   development exe has about 4,900 such names; the release exe has none. This
   proves the recomp function table and bodies are not linked. It looks inside
   every `.exe`/`.dll`/`.so` of a zip or APK.
2. **Byte-pattern scan** (local only: needs `extracted/` from the disc).
   About 1,000 32-byte windows, evenly spaced over the boot executable and
   every overlay (`*.PRG`), are searched for in the artifact, so a binary
   that embedded the raw MIPS code or tables would be caught. Padding,
   repeats and counting tables (which occur in any binary) are skipped. It
   is a sample, not a proof of absence of a tiny copied fragment. The CI
   skips it automatically.

`tools/android.py check-no-game-code` additionally checks the unstripped
`.so` Gradle kept. The check is
validated both ways: the development exe fails it, the release exe passes.

## Windows

```
python -I tools/package_release.py windows --version 0.1.0
```

Builds `build/release` (MinGW, static
libstdc++/libgcc), runs the check, stages `dist/ItinerantTale-<V>-windows-x64/`
(exe, MinGW DLLs resolved with `objdump -p`, `configs/`, interpreter
metadata, `assets/`, `DISC/` with its instruction file, licences,
`README.txt`, `Play.bat`), zips it and re-checks the zip. Releases ship only that zip. `--installer`
still builds a local installer for testing (never attached to a release): it
compiles `installer/itinerant_tale.iss` with Inno Setup (`winget install
JRSoftware.InnoSetup`). The installer is per-user by default
(`%LOCALAPPDATA%\Programs\Itinerant Tale`) because saves, settings and
`game_assets/` are written beside the exe. Shortcuts pass
`--config configs/vagrant_story.toml` with the install folder as the working
folder (the zip's `Play.bat` does the same).

Verify by unzipping into a clean folder and running with only
`C:\Windows\System32` on `PATH` and `PS1_DISC` pointing at your image.

## Android

```
python -I tools/package_release.py android --version 0.1.0
```

Runs `tools/android.py build --release` (arm64-v8a and
x86_64; needs the toolchain in docs/android.md), checks the APK, and copies it
to `dist/ItinerantTale-<V>-android-universal.apk` (`-universal-debug.apk` when
it is signed with the debug key). The release workflow attaches only a
release-key APK: a debug-key one stays a workflow artifact. versionName is the version,
versionCode is `major*10000 + minor*100 + patch`.

**Signing.** Without configuration the release APK is signed with the debug
key: installable by sideloading, fine for testing. For a real key, keep the
keystore outside the repository and set `IT_KEYSTORE` (path),
`IT_KEYSTORE_PASSWORD`, `IT_KEY_ALIAS` (and `IT_KEY_PASSWORD` if it differs)
in the environment before running the script. Once users have installed a
build, keep using the same key: Android refuses updates signed with another.

## Linux

```
python -I tools/package_release.py linux --version 0.1.0 --appimage
```

Linux only (WSL works). Fetches SDL2's source (`tools/android.py fetch`),
builds `build/linux-release` with it (`-DIT_SDL2_SOURCE_DIR`), checks the
executable, and writes `dist/ItinerantTale-<V>-linux-x86_64.tar.gz` (a
portable folder with `play.sh`) and, with `--appimage`,
`dist/ItinerantTale-<V>-linux-x86_64.AppImage` (appimagetool is downloaded into
`build/tools/` if it is not on `PATH`). Build releases on the oldest glibc you
want to support: CI uses Ubuntu 22.04 (glibc 2.35).

## RecompLauncher (`recomplauncher.json`)

[RecompLauncher](https://github.com/elripalda/RecompLauncher) installs and
updates the game from the GitHub release and sets it up from the player's
disc image. Everything it needs is in `recomplauncher.json` at the repo root
(its format: RecompLauncher's `docs/DEVELOPERS.md`). `package_release.py`
copies it to the top of the Windows zip and the Linux tar.gz, next to the
program, and to the root of the AppImage. Keep it in step when command-line
options or file places change.

- **Start.** `ItinerantTale.exe` on Windows; on Linux the AppImage (the
  launcher unpacks it and runs `AppRun`) or the tarball's `play.sh`. Args:
  `--data {data} --game=<the player's image>`.
- **`--data DIR`** (or `RECOMPLAUNCHER_DATA`, which the launcher always sets):
  the game makes `DIR` its working folder, so memory cards, `settings.toml`,
  `controls.toml`, `savestates/`, `game_assets/`, `texture_packs/`,
  `bug_reports/` and `last_played.log` all go there, and reads its own
  `configs/` and `generated/` from the executable's folder. Without either,
  nothing changes. `AppRun` skips its `~/.local/share` folder when
  `RECOMPLAUNCHER_DATA` is set.
- **`--game PATH`**: the disc image to play (the same as `PS1_DISC`, below it
  in priority). With no `--config` and no game file, the program uses
  `configs/vagrant_story.toml` beside itself, so it also starts when run
  with no arguments.
- **Verification.** `check.ids` lists every supported serial, and `dumps` the
  redump track sizes and CRC-32s from `configs/vagrant_story_dumps.toml`.
- **No self-update.** The game never updates itself, so nothing needs to be
  turned off under the launcher. Keep it that way, or skip it when
  `RECOMPLAUNCHER=1`.
- **Android.** RecompLauncher (0.95 and later) installs the APK from the same
  GitHub release: it picks the file with `android` and `arm64` or `universal`
  in its name, and Android players see the game. It needs the APK signed with
  the project's own release key, the same one for every release (the
  `IT_KEYSTORE_*` secrets), and a `versionCode` that goes up, which
  `package_release.py` derives from the version. The manifest has a
  `LEANBACK_LAUNCHER` entry and a banner for Android TV, and RecompLauncher's
  save door (`com.recomplauncher.savedoor.RecompSaveDoor`, copied unchanged,
  GPL-3.0) lets the launcher back up `memcards/` and `savestates/` from the
  app's `Android/data` folder. Phone and PC saves are kept apart
  (no `android_saves_shared`). The APK has no `recomplauncher.json` of its
  own: the launcher uses the PC release's file, its `inputs` included, to
  offer the player's disc in Android's file picker.
- Release file names say the system and processor
  (`-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-x86_64.AppImage`):
  the launcher picks a download by those words.

## CI (`.github/workflows/release.yml`)

Manual (`workflow_dispatch` with a version) or a `v*` tag push. It runs the
game-data guard, builds all three packages on GitHub runners with no disc and no
recompiled code (the byte scan skips itself, the symbol scan runs), and
creates a **draft** release with the files attached. A person reviews it and
presses Publish. Optional secrets for a real Android key: `IT_KEYSTORE_B64`
(base64 of the keystore), `IT_KEYSTORE_PASSWORD`, `IT_KEY_ALIAS`.

## Release checklist

1. `python -I tools/regress.py --cpu interp` passes; the guard passes.
2. Run `package_release.py` for each target locally; run the local byte scan
   (it runs inside the script when `extracted/` exists).
3. Boot the unzipped Windows package against your disc and look at a
   screenshot.
4. Tag `v<version>`, push the tag (or start the workflow), review the draft,
   publish.
