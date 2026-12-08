#!/usr/bin/env python3
"""Build and run the Android app (docs/android.md).

  python -I tools/android.py fetch              SDL2 source -> android/third_party/SDL2
  python -I tools/android.py build [--flavor interp|recomp] [--abi x86_64] [--release]
  python -I tools/android.py install [--flavor interp|recomp] [--release]
  python -I tools/android.py check-no-game-code [--release]   the interp APK has no game code
  python -I tools/android.py run [--disc PATH] [--env NAME=value ...] [--args "..."]
  python -I tools/android.py shot OUT.png        screenshot from the device

Flavours: `interp` (default) is the shippable APK, the runtime without the
recompiled code (the cached interpreter runs the game from the player's
disc). `recomp` compiles generated/recompiled_out.cpp from this machine (run
tools/regen.py first): game-derived, never share that APK. Nothing either
produces is committed: android/build/, android/app/build/, android/.gradle/
and android/third_party/ are ignored.
"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
ANDROID = REPO / "android"
SDL_VERSION = "2.32.10"
SDL_URL = (f"https://github.com/libsdl-org/SDL/releases/download/"
           f"release-{SDL_VERSION}/SDL2-{SDL_VERSION}.tar.gz")
SDL_DIR = ANDROID / "third_party" / "SDL2"
PACKAGE = "io.github.itineranttale"
ACTIVITY = f"{PACKAGE}/.ItinerantActivity"
GRADLE_VERSION = "8.11.1"


def sdk_root() -> Path:
    for var in ("ANDROID_HOME", "ANDROID_SDK_ROOT"):
        if os.environ.get(var):
            return Path(os.environ[var])
    if os.name == "nt":
        return Path(os.environ.get("LOCALAPPDATA", "")) / "Android" / "Sdk"
    return Path.home() / "Android" / "Sdk"


def adb() -> str:
    exe = sdk_root() / "platform-tools" / ("adb.exe" if os.name == "nt" else "adb")
    return str(exe) if exe.exists() else "adb"


def gradle() -> str:
    found = shutil.which("gradle")
    if found:
        return found
    local = sdk_root().parent / f"gradle-{GRADLE_VERSION}" / "bin" / (
        "gradle.bat" if os.name == "nt" else "gradle")
    if local.exists():
        return str(local)
    sys.exit(f"gradle not found: put Gradle {GRADLE_VERSION} on PATH or in {local.parents[1]}")


def fetch(_args) -> None:
    if (SDL_DIR / "CMakeLists.txt").exists():
        print(f"SDL2 {SDL_VERSION}: {SDL_DIR} (present)")
        return
    SDL_DIR.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        tgz = Path(tmp) / "sdl.tar.gz"
        print(f"downloading {SDL_URL}")
        urllib.request.urlretrieve(SDL_URL, tgz)
        with tarfile.open(tgz) as tf:
            tf.extractall(tmp, filter="data")
        shutil.move(str(Path(tmp) / f"SDL2-{SDL_VERSION}"), SDL_DIR)
    print(f"SDL2 {SDL_VERSION}: {SDL_DIR}")


def build(args) -> None:
    fetch(args)
    if args.flavor == "recomp" and not (REPO / "generated" / "recompiled_out.cpp").exists():
        sys.exit("generated/recompiled_out.cpp not found: run `python -I tools/regen.py` first")
    env = dict(os.environ, ANDROID_HOME=str(sdk_root()))
    task = f"assemble{args.flavor.capitalize()}{'Release' if args.release else 'Debug'}"
    cmd = [gradle(), "-p", str(ANDROID), task, "--console=plain"]
    if args.abi:
        cmd.append(f"-Pabi={args.abi}")
    if args.version_name:
        cmd.append(f"-PitVersionName={args.version_name}")
    if args.version_code:
        cmd.append(f"-PitVersionCode={args.version_code}")
    print(" ".join(cmd))
    sys.exit(subprocess.call(cmd, env=env))


def apk_path(flavor: str, release: bool) -> Path:
    kind = "release" if release else "debug"
    return (ANDROID / "app" / "build" / "outputs" / "apk" / flavor / kind /
            f"app-{flavor}-{kind}.apk")


def install(args) -> None:
    apk = apk_path(args.flavor, args.release)
    if not apk.exists():
        sys.exit(f"{apk} not found: run `tools/android.py build --flavor {args.flavor}` first")
    sys.exit(subprocess.call([adb(), "install", "-r", str(apk)]))


# Names the recompiler gives translated game functions (ps1recomp):
# func_<address>, overlay_<NAME>__<address>, and its dispatch table.
GAME_CODE_RE = re.compile(rb"func_[0-9A-Fa-f]{8}|overlay_[A-Z0-9]+__[0-9A-Fa-f]{8}")


def check_no_game_code(args) -> None:
    """The interp APK's native libraries contain no recompiled game code.

    Two checks per libItinerantTale.so: no symbol or string a translated
    function would leave (func_XXXXXXXX, overlay_NAME__XXXXXXXX), in the
    stripped library in the APK and in the unstripped one Gradle kept; and the
    size, next to the recomp flavour's when one was built (the translation is
    most of that library).
    """
    apk = apk_path("interp", args.release)
    if not apk.exists():
        sys.exit(f"{apk} not found: run `tools/android.py build --flavor interp` first")
    kind = "release" if args.release else "debug"
    other = apk_path("recomp", args.release)
    problems = 0
    with zipfile.ZipFile(apk) as z:
        libs = [n for n in z.namelist() if n.endswith("/libItinerantTale.so")]
        if not libs:
            sys.exit(f"{apk}: no libItinerantTale.so")
        for name in libs:
            data = z.read(name)
            abi = name.split("/")[1]
            hits = sorted(set(GAME_CODE_RE.findall(data)))
            full = list((ANDROID / "app" / "build" / "intermediates").glob(
                f"cxx/**/interp{kind.capitalize()}*/**/obj/{abi}/libItinerantTale.so")) or list(
                (ANDROID / "app" / "build" / "intermediates").glob(
                    f"*/interp{kind.capitalize()}/**/{abi}/libItinerantTale.so"))
            for f in full[:1]:
                hits += sorted(set(GAME_CODE_RE.findall(f.read_bytes())) - set(hits))
            size = f"{len(data) / 1e6:.1f} MB"
            if other.exists():
                with zipfile.ZipFile(other) as oz:
                    if name in oz.namelist():
                        size += f" (recomp flavour: {oz.getinfo(name).file_size / 1e6:.1f} MB)"
            status = "OK" if not hits else "GAME CODE FOUND"
            print(f"{name}: {size}, {len(hits)} recompiled-function names"
                  f"{' (unstripped copy checked too)' if full else ''}: {status}")
            for h in hits[:10]:
                print(f"  {h.decode()}")
            problems += len(hits)
    if problems:
        sys.exit(1)
    print(f"{apk.name}: no recompiled game code")


def run(args) -> None:
    subprocess.call([adb(), "shell", "am", "force-stop", PACKAGE])
    cmd = [adb(), "shell", "am", "start", "-n", ACTIVITY]
    if args.disc:
        cmd += ["--es", "disc", f"'{args.disc}'"]
    if args.env:
        cmd += ["--es", "env", f"'{';'.join(args.env)}'"]
    if args.args:
        cmd += ["--es", "args", f"'{args.args}'"]
    sys.exit(subprocess.call(cmd))


def shot(args) -> None:
    png = subprocess.run([adb(), "exec-out", "screencap", "-p"], capture_output=True,
                         check=True).stdout
    Path(args.out).write_bytes(png)
    print(f"{args.out}: {len(png)} bytes")


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("fetch").set_defaults(fn=fetch)
    b = sub.add_parser("build")
    b.add_argument("--flavor", choices=["interp", "recomp"], default="interp",
                   help="interp: shippable, no game code (default); recomp: development")
    b.add_argument("--abi", help="one ABI only (arm64-v8a or x86_64)")
    b.add_argument("--release", action="store_true")
    b.add_argument("--version-name", help="versionName (release packaging)")
    b.add_argument("--version-code", help="versionCode (release packaging)")
    b.set_defaults(fn=build)
    i = sub.add_parser("install")
    i.add_argument("--flavor", choices=["interp", "recomp"], default="interp")
    i.add_argument("--release", action="store_true")
    i.set_defaults(fn=install)
    c = sub.add_parser("check-no-game-code")
    c.add_argument("--release", action="store_true")
    c.set_defaults(fn=check_no_game_code)
    r = sub.add_parser("run")
    r.add_argument("--disc", help="a disc image path on the device (testing)")
    r.add_argument("--env", nargs="*", default=[], help="NAME=value for the runtime")
    r.add_argument("--args", help="extra command-line arguments")
    r.set_defaults(fn=run)
    s = sub.add_parser("shot")
    s.add_argument("out")
    s.set_defaults(fn=shot)
    a = ap.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
