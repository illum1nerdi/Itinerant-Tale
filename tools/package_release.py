#!/usr/bin/env python3
"""Build the public release packages (docs/releasing.md). Never publishes.

  python -I tools/package_release.py windows [--version V] [--installer] [--no-build]
  python -I tools/package_release.py android [--version V] [--no-build]
  python -I tools/package_release.py linux [--version V] [--appimage] [--no-build]

Everything goes under dist/ (ignored by git). Both packages are
interpreter-only: no generated/recompiled_out.cpp is linked, the Windows exe
is built with the stub (unconditional) and the APK is the single interpreter build.
tools/check_no_game_code.py runs on the result and the package is not
produced if it fails. In CI (no disc) the byte-pattern half of that check is
skipped automatically because extracted/ does not exist.

Windows: dist/ItinerantTale-<V>-windows-x64.zip (portable), and with --installer
dist/ItinerantTale-<V>-setup.exe (Inno Setup, installer/itinerant_tale.iss).
Android: dist/ItinerantTale-<V>-android.apk, signed with the debug key unless
IT_KEYSTORE is set (docs/releasing.md).
Linux: dist/ItinerantTale-<V>-linux-x86_64.tar.gz (portable folder, play.sh),
and with --appimage dist/ItinerantTale-<V>-linux-x86_64.AppImage (docs/linux.md).
SDL2 is built from source (the Android copy, tools/android.py fetch) and
shipped beside the executable.

Every package carries recomplauncher.json (RecompLauncher's setup file) at its
top, next to the program, and the AppImage has it at its root as well.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import stat
import struct
import subprocess
import sys
import tarfile
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DIST = REPO / "dist"
MINGW_BIN = Path(os.environ.get("MINGW_BIN", r"C:\msys64\mingw64\bin"))
CHECK = REPO / "tools" / "check_no_game_code.py"

# RecompLauncher's setup file (docs/releasing.md): at the top of every package.
LAUNCHER_JSON = REPO / "recomplauncher.json"

# configs/ files that are not for players (test scripts).
SKIP_CONFIGS = {"regress.toml"}


def run(cmd, **kw) -> None:
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def version(arg: str | None) -> str:
    if arg:
        return arg.lstrip("v")
    r = subprocess.run(["git", "describe", "--tags", "--always", "--dirty"], cwd=REPO,
                       capture_output=True, text=True)
    v = r.stdout.strip().lstrip("v") or "0.0.0"
    return re.sub(r"[^0-9A-Za-z._+-]", "-", v)


def numeric_version(v: str) -> str:
    """Inno wants a dotted version; keep digits only for the numeric part."""
    m = re.match(r"\d+(\.\d+){0,3}", v)
    return m.group(0) if m else "0.0.0"


def check_no_game_code(artifact: Path) -> None:
    run([sys.executable, "-I", CHECK, artifact])


# --- Windows -----------------------------------------------------------------

def dll_deps(binary: Path, seen: dict[str, Path]) -> None:
    """Resolve the MinGW DLLs a PE file needs, recursively (objdump -p)."""
    out = subprocess.run([str(MINGW_BIN / "objdump.exe"), "-p", str(binary)],
                         capture_output=True, text=True, check=True).stdout
    for name in re.findall(r"DLL Name: (\S+)", out):
        key = name.lower()
        if key in seen:
            continue
        local = MINGW_BIN / name
        if local.exists():  # a MinGW DLL we must ship; system DLLs are not here
            seen[key] = local
            dll_deps(local, seen)


def copy_tree(src: Path, dst: Path, skip=lambda p: False) -> None:
    for p in sorted(src.rglob("*")):
        rel = p.relative_to(src)
        if p.is_file() and not skip(p):
            (dst / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, dst / rel)


def write_symbol_map(exe: Path, out: Path, nm: str = "nm") -> None:
    """Function names by offset from the image base, for the crash stacks in
    crash reports ("+OFF" frames; tools/symbolize.py --map). The shipped exe is
    stripped (Linux) and its load address is random, so a released build's
    crash can only be named from the map made from that very build. Our own
    runtime's names only: an interpreter-only build holds no game code."""
    base = 0
    if exe.suffix.lower() == ".exe":
        d = exe.read_bytes()[:4096]
        pe = struct.unpack_from("<I", d, 0x3C)[0]
        magic = struct.unpack_from("<H", d, pe + 24)[0]
        base = (struct.unpack_from("<Q", d, pe + 48)[0] if magic == 0x20B
                else struct.unpack_from("<I", d, pe + 52)[0])
    r = subprocess.run([nm, "-n", "-C", "--defined-only", str(exe)],
                       capture_output=True, text=True, check=True)
    lines = []
    for line in r.stdout.splitlines():
        p = line.split(None, 2)
        if len(p) == 3 and p[1] in "tTwW":
            lines.append(f"{int(p[0], 16) - base:X} {p[1]} {p[2]}")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"{out} ({len(lines)} functions)")


def windows(args) -> Path:
    v = version(args.version)
    build = REPO / "build" / "release"
    env = dict(os.environ, PATH=str(MINGW_BIN) + os.pathsep + os.environ["PATH"])
    if not args.no_build:
        run(["cmake", "-S", REPO, "-B", build, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release"], env=env)
        run(["cmake", "--build", build, "-j", str(os.cpu_count() or 4), "--target", "ps1Runtime"],
            env=env)
    exe = build / "ps1recomp" / "ps1Runtime" / "ItinerantTale.exe"
    if not exe.exists():
        sys.exit(f"{exe} not found")
    check_no_game_code(exe)

    DIST.mkdir(exist_ok=True)
    name = f"ItinerantTale-{v}-windows-x64"
    stage = DIST / name
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir()
    shutil.copy2(exe, stage / "ItinerantTale.exe")
    DIST.mkdir(exist_ok=True)
    write_symbol_map(exe, DIST / f"{name}-symbols.txt", str(MINGW_BIN / "nm.exe"))

    dlls: dict[str, Path] = {}
    dll_deps(exe, dlls)
    for d in dlls.values():
        shutil.copy2(d, stage / d.name)
    print("bundled DLLs:", ", ".join(sorted(p.name for p in dlls.values())) or "(none)")

    copy_tree(REPO / "configs", stage / "configs", lambda p: p.name in SKIP_CONFIGS)
    (stage / "generated").mkdir()
    # Interpreter metadata: addresses, sizes and names only (no game code).
    shutil.copy2(REPO / "generated" / "vagrant_story_recomp.toml", stage / "generated")
    copy_tree(REPO / "assets", stage / "assets")
    (stage / "DISC").mkdir()
    shutil.copy2(REPO / "DISC" / "disc image goes here.txt", stage / "DISC")
    lic = stage / "LICENSES"
    lic.mkdir()
    shutil.copy2(REPO / "LICENSE", lic / "LICENSE.txt")
    shutil.copy2(REPO / "LICENSE", stage / "LICENSE.txt")  # the installer's licence page
    shutil.copy2(REPO / "THIRD_PARTY.md", lic / "THIRD_PARTY.md")
    shutil.copy2(REPO / "ps1recomp" / "LICENSE", lic / "ps1-recomp-LICENSE.txt")
    (lic / "BUNDLED_DLLS.txt").write_text(
        "Bundled MinGW-w64 runtime DLLs (" + ", ".join(sorted(p.name for p in dlls.values())) + ").\n"
        "SDL2: zlib licence, https://www.libsdl.org/license.php\n"
        "libwinpthread: MIT-style licence, https://github.com/mingw-w64/mingw-w64\n"
        "Source for these comes from the MSYS2 packages of the same names.\n", encoding="utf-8")
    shutil.copy2(REPO / "installer" / "README.txt", stage / "README.txt")
    shutil.copy2(LAUNCHER_JSON, stage / LAUNCHER_JSON.name)
    # Portable launcher: the game reads its config relative to the working folder.
    (stage / "Play.bat").write_text(
        '@echo off\r\ncd /d "%~dp0"\r\nstart "" "ItinerantTale.exe" --config configs/vagrant_story.toml\r\n',
        encoding="utf-8")

    # Nothing from the disc may have slipped in.
    bad = [p for p in stage.rglob("*") if p.suffix.lower() in
           (".bin", ".iso", ".cue", ".img", ".chd", ".prg", ".mcd", ".mcr")
           or p.name == "recompiled_out.cpp" or p.name == "SLUS_010.40"]
    if bad:
        sys.exit(f"game data in the package: {bad}")

    zpath = DIST / f"{name}.zip"
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in sorted(stage.rglob("*")):
            if p.is_file():
                z.write(p, Path(name) / p.relative_to(stage))
    check_no_game_code(zpath)
    print(f"{zpath} ({zpath.stat().st_size / 1e6:.1f} MB)")

    if args.installer:
        iscc = next((c for c in (
            shutil.which("ISCC"),
            Path(os.environ.get("LOCALAPPDATA", "")) / "Programs" / "Inno Setup 6" / "ISCC.exe",
            Path(r"C:\Program Files (x86)\Inno Setup 6\ISCC.exe"),
            Path(r"C:\Program Files\Inno Setup 6\ISCC.exe")) if c and Path(c).exists()), None)
        if not iscc:
            sys.exit("Inno Setup not found (winget install JRSoftware.InnoSetup)")
        run([iscc, f"/DStageDir={stage}", f"/DAppVersion={numeric_version(v)}",
             f"/DOutDir={DIST}", REPO / "installer" / "itinerant_tale.iss"])
        setup = DIST / f"ItinerantTale-{numeric_version(v)}-setup.exe"
        print(f"{setup} ({setup.stat().st_size / 1e6:.1f} MB)")
    return zpath


# --- Linux -------------------------------------------------------------------

LINUX = REPO / "installer" / "linux"
SDL_SRC = REPO / "android" / "third_party" / "SDL2"  # tools/android.py fetch
APPIMAGETOOL_URL = ("https://github.com/AppImage/appimagetool/releases/download/"
                    "continuous/appimagetool-x86_64.AppImage")
GAME_DATA_SUFFIXES = (".bin", ".iso", ".cue", ".img", ".chd", ".prg", ".mcd", ".mcr")


def no_game_data(stage: Path) -> None:
    bad = [p for p in stage.rglob("*") if p.suffix.lower() in GAME_DATA_SUFFIXES
           or p.name == "recompiled_out.cpp" or p.name == "SLUS_010.40"]
    if bad:
        sys.exit(f"game data in the package: {bad}")


def appimagetool() -> Path:
    if found := shutil.which("appimagetool"):
        return Path(found)
    tool = REPO / "build" / "tools" / "appimagetool-x86_64.AppImage"
    if not tool.exists():
        tool.parent.mkdir(parents=True, exist_ok=True)
        print(f"downloading {APPIMAGETOOL_URL}")
        urllib.request.urlretrieve(APPIMAGETOOL_URL, tool)
        tool.chmod(tool.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return tool


def linux(args) -> Path:
    if not sys.platform.startswith("linux"):
        sys.exit("the Linux package is built on Linux (or in CI)")
    v = version(args.version)
    build = REPO / "build" / "linux-release"
    if not args.no_build:
        run([sys.executable, "-I", REPO / "tools" / "android.py", "fetch"])
        run(["cmake", "-S", REPO, "-B", build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
             f"-DIT_SDL2_SOURCE_DIR={SDL_SRC}"])
        run(["cmake", "--build", build, "-j", str(os.cpu_count() or 4), "--target", "ps1Runtime"])
    exe = build / "ps1recomp" / "ps1Runtime" / "ItinerantTale"
    sdl = build / "SDL2" / "libSDL2-2.0.so.0"
    for f in (exe, sdl):
        if not f.exists():
            sys.exit(f"{f} not found (configure with -DIT_SDL2_SOURCE_DIR)")
    check_no_game_code(exe)

    DIST.mkdir(exist_ok=True)
    name = f"ItinerantTale-{v}-linux-x86_64"
    stage = DIST / name
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir()
    shutil.copy2(exe, stage / "ItinerantTale")
    write_symbol_map(exe, DIST / f"{name}-symbols.txt")  # before the strip below
    shutil.copy2(sdl.resolve(), stage / "libSDL2-2.0.so.0")  # the real file, not the link
    run(["strip", "--strip-unneeded", stage / "ItinerantTale", stage / "libSDL2-2.0.so.0"])
    copy_tree(REPO / "configs", stage / "configs", lambda p: p.name in SKIP_CONFIGS)
    (stage / "generated").mkdir()
    shutil.copy2(REPO / "generated" / "vagrant_story_recomp.toml", stage / "generated")
    copy_tree(REPO / "assets", stage / "assets")
    (stage / "DISC").mkdir()
    shutil.copy2(REPO / "DISC" / "disc image goes here.txt", stage / "DISC")
    lic = stage / "LICENSES"
    lic.mkdir()
    shutil.copy2(REPO / "LICENSE", lic / "LICENSE.txt")
    shutil.copy2(REPO / "THIRD_PARTY.md", lic / "THIRD_PARTY.md")
    shutil.copy2(REPO / "ps1recomp" / "LICENSE", lic / "ps1-recomp-LICENSE.txt")
    shutil.copy2(SDL_SRC / "LICENSE.txt", lic / "SDL2-LICENSE.txt")
    shutil.copy2(LINUX / "README.txt", stage / "README.txt")
    shutil.copy2(LINUX / "play.sh", stage / "play.sh")
    shutil.copy2(LAUNCHER_JSON, stage / LAUNCHER_JSON.name)
    for f in (stage / "ItinerantTale", stage / "play.sh"):
        f.chmod(0o755)
    no_game_data(stage)

    tpath = DIST / f"{name}.tar.gz"
    with tarfile.open(tpath, "w:gz", compresslevel=9) as t:
        t.add(stage, arcname=name)
    check_no_game_code(stage / "ItinerantTale")  # what ships, stripped
    print(f"{tpath} ({tpath.stat().st_size / 1e6:.1f} MB)")

    if args.appimage:
        appdir = DIST / f"ItinerantTale-{v}.AppDir"
        if appdir.exists():
            shutil.rmtree(appdir)
        shutil.copytree(stage, appdir / "opt" / "itinerant-tale", symlinks=True)
        shutil.copy2(LINUX / "AppRun", appdir / "AppRun")
        (appdir / "AppRun").chmod(0o755)
        shutil.copy2(LINUX / "itinerant-tale.desktop", appdir / "itinerant-tale.desktop")
        shutil.copy2(LAUNCHER_JSON, appdir / LAUNCHER_JSON.name)  # read from the image itself
        shutil.copy2(REPO / "assets" / "app_icon" / "icon_256.png", appdir / "itinerant-tale.png")
        icons = appdir / "usr" / "share" / "icons" / "hicolor" / "256x256" / "apps"
        icons.mkdir(parents=True)
        shutil.copy2(REPO / "assets" / "app_icon" / "icon_256.png", icons / "itinerant-tale.png")
        out = DIST / f"ItinerantTale-{v}-linux-x86_64.AppImage"
        # Extract-and-run: CI runners and containers have no FUSE.
        env = dict(os.environ, ARCH="x86_64", APPIMAGE_EXTRACT_AND_RUN="1")
        run([appimagetool(), "--no-appstream", appdir, out], env=env)
        print(f"{out} ({out.stat().st_size / 1e6:.1f} MB)")
    return tpath


# --- Android -----------------------------------------------------------------

def android(args) -> Path:
    v = version(args.version)
    # versionCode: monotonic from the numeric version (1.2.3 -> 10203).
    nums = [int(x) for x in (numeric_version(v).split(".") + ["0", "0"])[:3]]
    code = max(1, nums[0] * 10000 + nums[1] * 100 + nums[2])
    tool = REPO / "tools" / "android.py"
    if not args.no_build:
        run([sys.executable, "-I", tool, "build", "--release",
             "--version-name", v, "--version-code", str(code)])
    apk = (REPO / "android" / "app" / "build" / "outputs" / "apk" / "release" /
           "app-release.apk")
    if not apk.exists():
        sys.exit(f"{apk} not found")
    check_no_game_code(apk)
    run([sys.executable, "-I", tool, "check-no-game-code", "--release"])
    DIST.mkdir(exist_ok=True)
    out = DIST / f"ItinerantTale-{v}-android.apk"
    shutil.copy2(apk, out)
    signed = "release keystore" if os.environ.get("IT_KEYSTORE") else "debug key"
    print(f"{out} ({out.stat().st_size / 1e6:.1f} MB, signed with the {signed})")
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="target", required=True)
    w = sub.add_parser("windows")
    w.add_argument("--installer", action="store_true", help="also build the Inno Setup installer")
    a = sub.add_parser("android")
    lx = sub.add_parser("linux")
    lx.add_argument("--appimage", action="store_true", help="also build the AppImage")
    for p in (w, a, lx):
        p.add_argument("--version", help="default: git describe")
        p.add_argument("--no-build", action="store_true", help="package the existing build")
    args = ap.parse_args()
    {"windows": windows, "android": android, "linux": linux}[args.target](args)


if __name__ == "__main__":
    main()
