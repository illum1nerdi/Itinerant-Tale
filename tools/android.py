#!/usr/bin/env python3
"""Build and run the Android app (docs/android.md).

  python -I tools/android.py fetch              SDL2 source -> android/third_party/SDL2
  python -I tools/android.py build [--abi x86_64] [--release]
  python -I tools/android.py install [--abi x86_64]
  python -I tools/android.py run [--disc PATH] [--env NAME=value ...] [--args "..."]
  python -I tools/android.py shot OUT.png        screenshot from the device

The native build compiles generated/recompiled_out.cpp from this machine
(run tools/regen.py first). Nothing it produces is committed: android/build/,
android/app/build/, android/.gradle/ and android/third_party/ are ignored.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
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
    if not (REPO / "generated" / "recompiled_out.cpp").exists():
        sys.exit("generated/recompiled_out.cpp not found: run `python -I tools/regen.py` first")
    env = dict(os.environ, ANDROID_HOME=str(sdk_root()))
    task = "assembleRelease" if args.release else "assembleDebug"
    cmd = [gradle(), "-p", str(ANDROID), task, "--console=plain"]
    if args.abi:
        cmd.append(f"-Pabi={args.abi}")
    print(" ".join(cmd))
    sys.exit(subprocess.call(cmd, env=env))


def apk_path(release: bool) -> Path:
    kind = "release" if release else "debug"
    return ANDROID / "app" / "build" / "outputs" / "apk" / kind / f"app-{kind}.apk"


def install(args) -> None:
    apk = apk_path(args.release)
    if not apk.exists():
        sys.exit(f"{apk} not found: run `tools/android.py build` first")
    sys.exit(subprocess.call([adb(), "install", "-r", str(apk)]))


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
    b.add_argument("--abi", help="one ABI only (arm64-v8a or x86_64)")
    b.add_argument("--release", action="store_true")
    b.set_defaults(fn=build)
    i = sub.add_parser("install")
    i.add_argument("--release", action="store_true")
    i.set_defaults(fn=install)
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
