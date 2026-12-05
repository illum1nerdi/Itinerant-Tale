"""Name the frames of PS1_STALL_SAMPLE / PS1_WRITE_LOG lines ("[stall] #n +OFF ...").

The Windows sampler prints each host frame as an offset from the exe's load
base. This maps the offsets to the exe's own symbols (nm) and reports, per
sample, the innermost recompiled guest functions (func_XXXXXXXX,
overlay_<MODULE>__XXXXXXXX), plus a histogram over all samples, so a hang
names the guest loop it is spinning in.

Usage:  python -I tools/symbolize.py runs/<run>/run.log [--exe PATH] [--all]
"""
import argparse
import bisect
import collections
import os
import re
import struct
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build", "game", "ps1recomp", "ps1Runtime", "ItinerantTale.exe")
NM = r"C:\msys64\mingw64\bin\nm.exe"


def image_base(exe):
    with open(exe, "rb") as f:
        d = f.read(4096)
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    magic = struct.unpack_from("<H", d, pe + 24)[0]
    if magic == 0x20B:  # PE32+
        return struct.unpack_from("<Q", d, pe + 24 + 24)[0]
    return struct.unpack_from("<I", d, pe + 24 + 28)[0]


def load_symbols(exe):
    nm = NM if os.path.exists(NM) else "nm"
    out = subprocess.run([nm, "-n", "-C", exe], capture_output=True, text=True,
                         check=True).stdout
    addrs, names = [], []
    for line in out.splitlines():
        p = line.split(None, 2)
        if len(p) == 3 and p[1] in "tTwW":
            addrs.append(int(p[0], 16))
            names.append(p[2])
    return addrs, names


def guest(name):
    m = re.search(r"\b(func_[0-9A-F]{8}|overlay_[A-Z0-9]+__[0-9A-F]{8}|[A-Za-z_]\w*_[0-9A-F]{8})\b",
                  name)
    return m.group(1) if m else None


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("log")
    ap.add_argument("--exe", default=EXE)
    ap.add_argument("--all", action="store_true", help="print every sample")
    a = ap.parse_args()
    base = image_base(a.exe)
    addrs, names = load_symbols(a.exe)

    def name(off):
        va = base + off
        k = bisect.bisect_right(addrs, va) - 1
        return names[k] if k >= 0 else "?"

    inner = collections.Counter()
    chains = collections.Counter()
    n = 0
    for line in open(a.log, encoding="utf-8", errors="replace"):
        if not (line.startswith("[stall] #") or line.startswith("[wlog] #")):
            continue
        offs = [int(t[1:], 16) for t in line.split() if re.fullmatch(r"\+[0-9A-F]+", t)]
        frames = [name(o) for o in offs]
        g = [x for x in (guest(f) for f in frames) if x]
        n += 1
        if g:
            inner[g[0]] += 1
            chains[" < ".join(g[:5])] += 1
        if a.all:
            head = " ".join(t for t in line.split()[:6] if not t.startswith("+"))
            print(f"{head}: " + " < ".join(g[:8] or frames[:4]))
    print(f"{n} samples")
    print("innermost guest function:")
    for k, v in inner.most_common(12):
        print(f"  {v:4d}  {k}")
    print("call chains (innermost first):")
    for k, v in chains.most_common(8):
        print(f"  {v:4d}  {k}")


if __name__ == "__main__":
    sys.exit(main())
