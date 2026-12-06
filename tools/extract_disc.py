#!/usr/bin/env python3
"""Extract files from a PS1 disc image (ISO 9660).

Usage:
    python tools/extract_disc.py "ISO/Vagrant Story (USA).bin" extracted/ [--filter .PRG,.BIN]

A raw MODE2/2352 BIN (or a CUE naming one) is read directly.  Any other
format the runtime reads (CHD, ECM, CCD/IMG, MDS/MDF, PBP, ISO, multi-file
CUE) is first converted to a temporary BIN with the ps1disc tool (built with
the game: build/game/ps1recomp/ps1Runtime/ps1disc.exe).

Only Form 1 user data (2048 bytes/sector) is extracted, which is correct for
executables, overlays and ordinary data files.  XA audio and STR movies are
interleaved Form 2 sectors; pass --raw to dump those as full 2352-byte
sectors instead.
"""
import argparse
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile

SECTOR = 2352
FORM1_OFF = 24  # 12 sync + 4 header + 8 subheader
FORM1_LEN = 2048


def read_sector(f, lba):
    f.seek(lba * SECTOR)
    return f.read(SECTOR)


def read_user(f, lba, count):
    out = bytearray()
    for i in range(count):
        s = read_sector(f, lba + i)
        out += s[FORM1_OFF:FORM1_OFF + FORM1_LEN]
    return bytes(out)


def walk(f, lba, size, prefix, out):
    data = read_user(f, lba, (size + FORM1_LEN - 1) // FORM1_LEN)
    pos = 0
    while pos < len(data):
        rec_len = data[pos]
        if rec_len == 0:
            # Records never straddle a sector; skip to the next one.
            pos = (pos // FORM1_LEN + 1) * FORM1_LEN
            continue
        rec = data[pos:pos + rec_len]
        ext_lba = struct.unpack_from("<I", rec, 2)[0]
        ext_size = struct.unpack_from("<I", rec, 10)[0]
        flags = rec[25]
        name_len = rec[32]
        name = rec[33:33 + name_len].decode("ascii", "replace")
        pos += rec_len
        if name in ("\x00", "\x01"):
            continue
        name = name.split(";")[0]
        path = f"{prefix}/{name}"
        if flags & 2:
            walk(f, ext_lba, ext_size, path, out)
        else:
            out.append((path, ext_lba, ext_size))


def list_files(f):
    pvd = read_user(f, 16, 1)
    if pvd[1:6] != b"CD001":
        sys.exit("not an ISO 9660 image (no PVD at sector 16)")
    root = pvd[156:156 + 34]
    root_lba = struct.unpack_from("<I", root, 2)[0]
    root_size = struct.unpack_from("<I", root, 10)[0]
    files = []
    walk(f, root_lba, root_size, "", files)
    return files


REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def single_bin_of_cue(cue):
    """The BIN of a one-file, one-track MODE2/2352 cue, else None."""
    files, tracks = [], []
    with open(cue, encoding="utf-8-sig", errors="replace") as f:
        for line in f:
            words = line.strip().split()
            if not words:
                continue
            kw = words[0].upper()
            if kw == "FILE":
                rest = line.strip()[4:].strip()
                name = rest[1:rest.index('"', 1)] if rest.startswith('"') else rest.rsplit(None, 1)[0]
                files.append(name)
            elif kw == "TRACK":
                tracks.append(words[2].upper() if len(words) > 2 else "")
    if len(files) != 1 or not tracks or tracks[0] != "MODE2/2352":
        return None
    path = os.path.join(os.path.dirname(cue), files[0].replace("\\", "/"))
    return path if os.path.isfile(path) else None


def find_ps1disc():
    for pattern in ("build/game/ps1recomp/ps1Runtime/ps1disc*",
                    "build/tools/ps1Runtime/ps1disc*", "build/*/ps1Runtime/ps1disc*"):
        for p in glob.glob(os.path.join(REPO, pattern)):
            if os.path.isfile(p) and not p.endswith((".d", ".obj", ".o")):
                return p
    return None


def raw_bin(image, tmpdir):
    """A path to a raw 2352-byte-per-sector BIN of `image`."""
    ext = os.path.splitext(image)[1].lower()
    if ext == ".bin" and os.path.getsize(image) % SECTOR == 0:
        with open(image, "rb") as f:
            f.seek(16 * SECTOR + FORM1_OFF + 1)
            if f.read(5) == b"CD001":
                return image
    if ext == ".cue":
        b = single_bin_of_cue(image)
        if b:
            return b
    tool = find_ps1disc()
    if not tool:
        sys.exit(f"{image}: not a plain BIN; build ps1disc (cmake --build build/game "
                 "--target ps1disc) to read other image formats")
    out = os.path.join(tmpdir, "disc.bin")
    env = dict(os.environ)
    mingw = r"C:\msys64\mingw64\bin"
    if os.path.isdir(mingw):
        env["PATH"] = mingw + os.pathsep + env.get("PATH", "")
    r = subprocess.run([tool, "convert", image, out], env=env)
    if r.returncode not in (0, 1) or not os.path.exists(out):
        sys.exit(f"{image}: ps1disc could not read the image")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin")
    ap.add_argument("outdir")
    ap.add_argument("--filter", default="", help="comma list of suffixes, e.g. .PRG,.BIN")
    ap.add_argument("--list", action="store_true", help="list only")
    ap.add_argument("--raw", action="store_true", help="dump full 2352-byte sectors")
    args = ap.parse_args()

    suffixes = [s.upper() for s in args.filter.split(",") if s]
    tmpdir = tempfile.mkdtemp(prefix="extract_disc_")
    try:
        extract(args, suffixes, raw_bin(args.bin, tmpdir))
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def extract(args, suffixes, image):
    with open(image, "rb") as f:
        files = list_files(f)
        for path, lba, size in files:
            if suffixes and not any(path.upper().endswith(s) for s in suffixes):
                continue
            if args.list:
                print(f"{lba:7d} {size:10d} {path}")
                continue
            dest = os.path.join(args.outdir, path.lstrip("/"))
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            n = (size + FORM1_LEN - 1) // FORM1_LEN
            if args.raw:
                f.seek(lba * SECTOR)
                blob = f.read(n * SECTOR)
            else:
                blob = read_user(f, lba, n)[:size]
            with open(dest, "wb") as o:
                o.write(blob)
        if not args.list:
            print(f"extracted to {args.outdir}")


if __name__ == "__main__":
    main()
