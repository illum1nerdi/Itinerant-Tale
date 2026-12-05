#!/usr/bin/env python3
"""Infer the RAM load address of a raw PS1 code overlay.

A MIPS `jal` encodes an absolute target.  When an overlay calls its own
functions, those targets fall inside [base, base+size) and land on function
prologues (`addiu sp, sp, -N`).  We score candidate bases by how many in-range
`jal` targets hit a prologue, which pins the base down exactly.

Usage:
    python tools/find_overlay_base.py extracted/BATTLE/BATTLE.PRG [more files...]
"""
import collections
import struct
import sys

def words(blob):
    n = len(blob) // 4
    return struct.unpack_from(f"<{n}I", blob, 0)

def is_prologue(w):
    # addiu $sp, $sp, -imm   (opcode 0x09, rs=rt=29, negative immediate)
    return (w >> 16) == 0x27BD and (w & 0x8000)

def analyse(path, align=0x800):
    blob = open(path, "rb").read()
    ws = words(blob)
    prologues = {i * 4 for i, w in enumerate(ws) if is_prologue(w)}
    jal_targets = [((w & 0x03FFFFFF) << 2) | 0x80000000 for w in ws if (w >> 26) == 3]
    if not jal_targets:
        return path, None, 0, 0, len(jal_targets)

    # Each (target - prologue_offset) is a vote for a base address.
    votes = collections.Counter()
    tset = collections.Counter(jal_targets)
    for t, c in tset.items():
        for p in prologues:
            base = t - p
            if base % align == 0 and 0x80010000 <= base < 0x80200000:
                votes[base] += c
    if not votes:
        return path, None, 0, len(prologues), len(jal_targets)
    best, score = votes.most_common(1)[0]
    in_range = sum(c for t, c in tset.items() if best <= t < best + len(blob))
    return path, best, score, in_range, len(jal_targets)

def main():
    for p in sys.argv[1:]:
        path, base, score, in_range, total = analyse(p)
        if base is None:
            print(f"{path}: no candidate (jal={total})")
            continue
        conf = score / in_range if in_range else 0.0
        print(f"{path}: base=0x{base:08X}  prologue-hits={score}/{in_range} "
              f"in-range jal ({conf:.0%})  total jal={total}")

if __name__ == "__main__":
    main()
