#!/usr/bin/env python3
"""Extract files from a PS1 MODE2/2352 BIN image (ISO 9660).

Usage:
    python tools/extract_disc.py "ISO/Vagrant Story (USA).bin" extracted/ [--filter .PRG,.BIN]

Only Form 1 user data (2048 bytes/sector) is extracted, which is correct for
executables, overlays and ordinary data files.  XA audio and STR movies are
interleaved Form 2 sectors; pass --raw to dump those as full 2352-byte
sectors instead.
"""
import argparse
import os
import struct
import sys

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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin")
    ap.add_argument("outdir")
    ap.add_argument("--filter", default="", help="comma list of suffixes, e.g. .PRG,.BIN")
    ap.add_argument("--list", action="store_true", help="list only")
    ap.add_argument("--raw", action="store_true", help="dump full 2352-byte sectors")
    args = ap.parse_args()

    suffixes = [s.upper() for s in args.filter.split(",") if s]
    with open(args.bin, "rb") as f:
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
