#!/usr/bin/env python3
"""Dependency-free MIPS R3000A (+GTE) disassembler for Vagrant Story modules.

Examples:
    python tools/disasm.py 0x8001F544                 # 32 instrs at boot entry
    python tools/disasm.py 0x80068800 -m TITLE --func # one function in TITLE.PRG
    python tools/disasm.py 0x80068800 -m BATTLE -n 200
    python tools/disasm.py --xrefs 0x8001F964         # who jal's this address
    python tools/disasm.py --where 0x80102900         # which modules cover it
    python tools/disasm.py VSync --func               # by name (tools/symbols/)

Names come from tools/symbols/ (see tools/import_symbols.py). Function starts
print as `name:` labels; jal/j targets get a `<name>` comment.

Address ranges shared by several overlays need -m to pick one.
"""
import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vsmap  # noqa: E402

R = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
     "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
     "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
     "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]

GTE_OPS = {0x01: "RTPS", 0x06: "NCLIP", 0x0C: "OP", 0x10: "DPCS", 0x11: "INTPL",
           0x12: "MVMVA", 0x13: "NCDS", 0x14: "CDP", 0x16: "NCDT", 0x1B: "NCCS",
           0x1C: "CC", 0x1E: "NCS", 0x20: "NCT", 0x28: "SQR", 0x29: "DCPL",
           0x2A: "DPCT", 0x2D: "AVSZ3", 0x2E: "AVSZ4", 0x30: "RTPT", 0x3D: "GPF",
           0x3E: "GPL", 0x3F: "NCCT"}

SPECIAL = {0x00: "sll", 0x02: "srl", 0x03: "sra", 0x04: "sllv", 0x06: "srlv",
           0x07: "srav", 0x08: "jr", 0x09: "jalr", 0x0C: "syscall", 0x0D: "break",
           0x10: "mfhi", 0x11: "mthi", 0x12: "mflo", 0x13: "mtlo", 0x18: "mult",
           0x19: "multu", 0x1A: "div", 0x1B: "divu", 0x20: "add", 0x21: "addu",
           0x22: "sub", 0x23: "subu", 0x24: "and", 0x25: "or", 0x26: "xor",
           0x27: "nor", 0x2A: "slt", 0x2B: "sltu"}

IMM_ALU = {0x08: "addi", 0x09: "addiu", 0x0A: "slti", 0x0B: "sltiu",
           0x0C: "andi", 0x0D: "ori", 0x0E: "xori"}
LOADSTORE = {0x20: "lb", 0x21: "lh", 0x22: "lwl", 0x23: "lw", 0x24: "lbu",
             0x25: "lhu", 0x26: "lwr", 0x28: "sb", 0x29: "sh", 0x2A: "swl",
             0x2B: "sw", 0x2E: "swr", 0x32: "lwc2", 0x3A: "swc2"}
BRANCH = {0x04: "beq", 0x05: "bne", 0x06: "blez", 0x07: "bgtz"}


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def decode(w, pc):
    """Return (text, kind) where kind marks control flow for --func."""
    op = w >> 26
    rs, rt, rd = (w >> 21) & 31, (w >> 16) & 31, (w >> 11) & 31
    sh, fn, imm = (w >> 6) & 31, w & 63, w & 0xFFFF
    if w == 0:
        return "nop", None
    if op == 0:
        m = SPECIAL.get(fn)
        if m is None:
            return f".word 0x{w:08X}", None
        if fn in (0x00, 0x02, 0x03):
            return f"{m:7} {R[rd]}, {R[rt]}, {sh}", None
        if fn in (0x04, 0x06, 0x07):
            return f"{m:7} {R[rd]}, {R[rt]}, {R[rs]}", None
        if fn == 0x08:
            return f"{m:7} {R[rs]}", ("ret" if rs == 31 else "jr")
        if fn == 0x09:
            return f"{m:7} {R[rd]}, {R[rs]}", "call"
        if fn in (0x0C, 0x0D):
            return f"{m:7} 0x{(w >> 6) & 0xFFFFF:X}", None
        if fn in (0x10, 0x12):
            return f"{m:7} {R[rd]}", None
        if fn in (0x11, 0x13):
            return f"{m:7} {R[rs]}", None
        if fn in (0x18, 0x19, 0x1A, 0x1B):
            return f"{m:7} {R[rs]}, {R[rt]}", None
        return f"{m:7} {R[rd]}, {R[rs]}, {R[rt]}", None
    if op == 1:
        names = {0: "bltz", 1: "bgez", 16: "bltzal", 17: "bgezal"}
        m = names.get(rt, f"regimm{rt}")
        return f"{m:7} {R[rs]}, 0x{pc + 4 + (s16(imm) << 2) & 0xFFFFFFFF:08X}", "branch"
    if op in (2, 3):
        tgt = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
        return f"{'j' if op == 2 else 'jal':7} 0x{tgt:08X}", ("jump" if op == 2 else "call")
    if op in BRANCH:
        tgt = (pc + 4 + (s16(imm) << 2)) & 0xFFFFFFFF
        if op in (4, 5):
            return f"{BRANCH[op]:7} {R[rs]}, {R[rt]}, 0x{tgt:08X}", "branch"
        return f"{BRANCH[op]:7} {R[rs]}, 0x{tgt:08X}", "branch"
    if op in IMM_ALU:
        v = imm if op in (0x0C, 0x0D, 0x0E) else s16(imm)
        vs = f"0x{v:X}" if op in (0x0C, 0x0D, 0x0E) else str(v)
        return f"{IMM_ALU[op]:7} {R[rt]}, {R[rs]}, {vs}", None
    if op == 0x0F:
        return f"{'lui':7} {R[rt]}, 0x{imm:04X}", None
    if op in LOADSTORE:
        reg = f"${rt}" if op in (0x32, 0x3A) else R[rt]
        return f"{LOADSTORE[op]:7} {reg}, {s16(imm)}({R[rs]})", None
    if op in (0x10, 0x12):  # COP0 / COP2
        cop = op >> 1 & 3 if False else (0 if op == 0x10 else 2)
        if w & (1 << 25):
            if cop == 2:
                return f"{GTE_OPS.get(fn, 'cop2'):7} 0x{w & 0x1FFFFFF:07X}", None
            return ("rfe", None) if fn == 0x10 else (f"cop0    0x{w & 0x1FFFFFF:X}", None)
        names = {0: "mfc", 2: "cfc", 4: "mtc", 6: "ctc"}
        m = names.get(rs)
        if m:
            return f"{m}{cop:<4} {R[rt]}, ${rd}", None
    return f".word 0x{w:08X}", None


def word_at(data, base, addr):
    off = addr - base
    if off < 0 or off + 4 > len(data):
        return None
    return struct.unpack_from("<I", data, off)[0]


def pick_module(addr, name):
    if name:
        return name.upper()
    mods = vsmap.modules_at(addr)
    if not mods:
        sys.exit(f"0x{addr:08X} is not covered by any known module")
    if len(mods) > 1:
        sys.exit(f"0x{addr:08X} is shared by {', '.join(mods)}; pass -m NAME")
    return mods[0]


def disasm(addr, module, count, func_mode):
    data, base = vsmap.load_module(module)
    print(f"; {module} @ 0x{base:08X}")
    pc, stop_after = addr, None
    for _ in range(count if not func_mode else 100000):
        w = word_at(data, base, pc)
        if w is None:
            print("; <end of module>")
            break
        text, kind = decode(w, pc)
        label = vsmap.symbols(module).get(pc)
        if label:
            print(f"{label}:")
        if kind in ("call", "jump") and w >> 26 in (2, 3):
            tgt = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            name = vsmap.symbol_name(module, tgt)
            if name:
                text = f"{text:30} <{name}>"
        print(f"{pc:08X}:  {w:08X}  {text}")
        if stop_after is not None and pc >= stop_after:
            break
        if func_mode and kind == "ret":
            stop_after = pc + 4  # include the delay slot
        pc += 4


def xrefs(target):
    names = ["BOOT"] + list(vsmap.OVERLAYS)
    for name in names:
        try:
            data, base = vsmap.load_module(name)
        except FileNotFoundError:
            continue
        n = len(data) // 4
        for i, w in enumerate(struct.unpack_from(f"<{n}I", data)):
            if w >> 26 in (2, 3):
                pc = base + i * 4
                tgt = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
                if tgt == target:
                    kind = "jal" if w >> 26 == 3 else "j"
                    where = vsmap.containing_symbol(name, pc)
                    where = f"  in {where[0]}+0x{where[1]:X}" if where else ""
                    print(f"{name:9} 0x{pc:08X}  {kind} 0x{target:08X}{where}")


def parse_addr(text, module=None):
    """Hex address, or a symbol name from tools/symbols/. Returns (addr, module)."""
    try:
        return int(text, 16), module
    except ValueError:
        pass
    hits = vsmap.find_symbol(text)
    if module:
        hits = [h for h in hits if h[0] == module.upper()]
    if not hits:
        sys.exit(f"unknown symbol {text!r} (see tools/symbols/)")
    if len(hits) > 1:
        sys.exit(f"{text} is in {', '.join(m for m, _ in hits)}; pass -m NAME")
    return hits[0][1], hits[0][0]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addr", nargs="?")
    ap.add_argument("-m", "--module", help="BOOT or overlay name (see tools/vsmap.py)")
    ap.add_argument("-n", "--count", type=int, default=32)
    ap.add_argument("--func", action="store_true", help="stop after jr ra + delay slot")
    ap.add_argument("--xrefs", metavar="ADDR", help="list jal/j sites targeting ADDR")
    ap.add_argument("--where", metavar="ADDR", help="list modules covering ADDR")
    a = ap.parse_args()
    if a.xrefs:
        return xrefs(parse_addr(a.xrefs, a.module)[0])
    if a.where:
        print(", ".join(vsmap.modules_at(parse_addr(a.where, a.module)[0])) or "none")
        return
    if not a.addr:
        ap.error("addr required")
    addr, module = parse_addr(a.addr, a.module)
    disasm(addr, pick_module(addr, module), a.count, a.func)


if __name__ == "__main__":
    main()
