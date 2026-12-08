#!/usr/bin/env python3
"""Prove a release artifact contains no game code.

Usage:
    python -I tools/check_no_game_code.py ARTIFACT [ARTIFACT...] [--extracted extracted] [--no-bytes]

ARTIFACT is an .exe/.dll/.so, or a .zip/.apk (every native file inside is
checked). Two checks:

1. Symbol scan (always, works in CI without a disc). The static recompiler
   names every translated function `func_XXXXXXXX` or
   `overlay_NAME__XXXXXXXX`; a binary with none of those names (and none of
   the generated dispatch/lookup tables' tell-tale count of them) has no
   recompiled_out.cpp in it. Also fails on the string `recompiled_out.cpp`
   paired with such names (debug info).

2. Byte-pattern scan (local only: needs the player's disc extracted into
   `extracted/`, skipped with a note when it is absent or with --no-bytes).
   Windows of 32 bytes are sampled from the game's executable and overlays
   (SLUS_010.40 and every *.PRG) and searched for in the artifact, so a
   build that embedded the raw MIPS code or tables is caught too.

Exit status 0 = clean, 1 = game code found, 2 = usage / nothing to check.
"""
import argparse
import io
import re
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Names the recompiler gives translated game functions (ps1recomp).
GAME_CODE_RE = re.compile(rb"func_[0-9A-Fa-f]{8}|overlay_[A-Z0-9]+__[0-9A-Fa-f]{8}")
NATIVE_EXT = (".exe", ".dll", ".so")
WINDOW = 32
SAMPLES = 1500


def symbol_hits(data: bytes) -> list[bytes]:
    return sorted(set(GAME_CODE_RE.findall(data)))


def distinctive(w: bytes) -> bool:
    """Skip padding, repeats and counting tables (they occur in any binary)."""
    if len({w[j:j + 4] for j in range(0, len(w), 4)}) < len(w) // 4:
        return False
    if len(set(w)) < 12:
        return False
    for size in (1, 2, 4):  # arithmetic sequences of 8/16/32-bit values
        v = [int.from_bytes(w[j:j + size], "little") for j in range(0, len(w), size)]
        if len({b - a for a, b in zip(v, v[1:])}) <= 1:
            return False
    return True


def game_windows(extracted: Path) -> list[tuple[str, bytes]]:
    """Evenly spaced code windows from the boot exe and every overlay."""
    files = []
    exe = extracted / "SLUS_010.40"
    if exe.exists():
        files.append(exe)
    files += sorted(p for p in extracted.rglob("*") if p.suffix.upper() == ".PRG")
    out: list[tuple[str, bytes]] = []
    if not files:
        return out
    per = max(1, SAMPLES // len(files))
    for f in files:
        d = f.read_bytes()
        start = 0x800 if f.name == "SLUS_010.40" else 0  # PS-X EXE header
        body = d[start:]
        n = len(body) // WINDOW
        if n < 1:
            continue
        got = 0
        step = max(1, n // per)
        for i in range(0, n, step):
            w = body[i * WINDOW:(i + 1) * WINDOW]
            if distinctive(w):
                out.append((f.name, w))
                got += 1
                if got >= per:
                    break
    return out


def native_members(path: Path):
    """Yield (label, bytes) for each native file in the artifact."""
    if path.suffix.lower() in (".zip", ".apk"):
        with zipfile.ZipFile(path) as z:
            for n in z.namelist():
                if n.lower().endswith(NATIVE_EXT):
                    yield f"{path.name}!{n}", z.read(n)
    else:
        yield path.name, path.read_bytes()


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("artifacts", nargs="+", type=Path)
    ap.add_argument("--extracted", type=Path, default=ROOT / "extracted")
    ap.add_argument("--no-bytes", action="store_true", help="symbol scan only (CI)")
    args = ap.parse_args()

    windows: list[tuple[str, bytes]] = []
    if args.no_bytes:
        print("byte-pattern scan: skipped (--no-bytes)")
    elif not args.extracted.is_dir():
        print(f"byte-pattern scan: skipped ({args.extracted} not found; needs the local disc)")
    else:
        windows = game_windows(args.extracted)
        print(f"byte-pattern scan: {len(windows)} windows of {WINDOW} bytes from the game's code")

    checked = problems = 0
    for art in args.artifacts:
        if not art.exists():
            print(f"{art}: not found")
            return 2
        for label, data in native_members(art):
            checked += 1
            hits = symbol_hits(data)
            byte_hits = [name for name, w in windows if data.find(w) >= 0]
            status = "OK" if not hits and not byte_hits else "GAME CODE FOUND"
            print(f"{label}: {len(data) / 1e6:.1f} MB, {len(hits)} recompiled-function names, "
                  f"{len(byte_hits)} game byte windows: {status}")
            for h in hits[:5]:
                print(f"  symbol {h.decode()}")
            for n in sorted(set(byte_hits))[:5]:
                print(f"  bytes from {n}")
            problems += bool(hits or byte_hits)
    if not checked:
        print("no native files to check")
        return 2
    if problems:
        print("FAIL: game code found")
        return 1
    print(f"OK: {checked} native file(s) contain no recompiled game code")
    return 0


if __name__ == "__main__":
    sys.exit(main())
