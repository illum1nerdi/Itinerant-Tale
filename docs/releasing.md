# Releasing

Public releases are two files attached to a GitHub Release: a Windows package
(portable zip, and an Inno Setup installer) and an Android APK. Both run the
game through the **cached interpreter** from the player's own disc image. No
game code and no game data is inside either (the user's decision, ROADMAP
"Public releases").

## The legal rules

- `generated/recompiled_out.cpp` is a translation of Square Enix's code. A
  binary that links it is game-derived and **must never be published**. The
  development build (`tools/regen.py`, `tools/smoke.py`) links it; the
  release builds do not.
- Release builds link the stub instead: desktop with
  `-DITINERANT_GAME_CODE=OFF` (sets `PS1RECOMP_USE_STUB`), Android with the
  `interp` flavour. Do not ship `build/game`, the Android `recomp` flavour or
  anything produced with `generated/recompiled_out.cpp` present and
  `ITINERANT_GAME_CODE` on.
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
`.so` Gradle kept and compares sizes with the recomp flavour. The check is
validated both ways: the development exe fails it, the release exe passes.

## Windows

```
python -I tools/package_release.py windows --version 0.1.0 --installer
```

Builds `build/release` (`-DITINERANT_GAME_CODE=OFF`, MinGW, static
libstdc++/libgcc), runs the check, stages `dist/ItinerantTale-<V>-windows/`
(exe, MinGW DLLs resolved with `objdump -p`, `configs/`, interpreter
metadata, `assets/`, `DISC/` with its instruction file, licences,
`README.txt`, `Play.bat`), zips it, re-checks the zip, and with `--installer`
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

Runs `tools/android.py build --flavor interp --release` (arm64-v8a and
x86_64; needs the toolchain in docs/android.md), checks the APK, and copies it
to `dist/ItinerantTale-<V>-android.apk`. versionName is the version,
versionCode is `major*10000 + minor*100 + patch`.

**Signing.** Without configuration the release APK is signed with the debug
key: installable by sideloading, fine for testing. For a real key, keep the
keystore outside the repository and set `IT_KEYSTORE` (path),
`IT_KEYSTORE_PASSWORD`, `IT_KEY_ALIAS` (and `IT_KEY_PASSWORD` if it differs)
in the environment before running the script. Once users have installed a
build, keep using the same key: Android refuses updates signed with another.

## CI (`.github/workflows/release.yml`)

Manual (`workflow_dispatch` with a version) or a `v*` tag push. It runs the
game-data guard, builds both packages on GitHub runners with no disc and no
recompiled code (the byte scan skips itself, the symbol scan runs), and
creates a **draft** release with the files attached. A person reviews it and
presses Publish. Optional secrets for a real Android key: `IT_KEYSTORE_B64`
(base64 of the keystore), `IT_KEYSTORE_PASSWORD`, `IT_KEY_ALIAS`.

## Release checklist

1. `python -I tools/regress.py --cpu interp` passes; the guard passes.
2. Run `package_release.py` for both targets locally; run the local byte scan
   (it runs inside the script when `extracted/` exists).
3. Boot the unzipped Windows package against your disc and look at a
   screenshot.
4. Tag `v<version>`, push the tag (or start the workflow), review the draft,
   publish.
