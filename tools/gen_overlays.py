"""Write [[overlays]] tables for the recompiler from the verified memory map.

Each overlay listed in configs/overlays.txt gets:
  - ram_base / size from tools/vsmap.py, and binary_path into extracted/
  - code_ranges: the compiled-code segments of rood-reverse's splat config
    (types c / asm / hasm, each running to the next segment); the whole
    module when no config exists. Only addresses and segment types are used.
  - functions: the function starts in tools/symbols/<MODULE>.txt inside the
    code ranges, plus jal targets from every other module that land there
    (e.g. the boot EXE's call to TITLE's entry point).

Usage:  python -I tools/gen_overlays.py            # print the TOML
        (tools/regen.py appends it to the generated config)
"""
import argparse
import bisect
import fnmatch
import glob
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dispatch_targets  # noqa: E402
import vsmap  # noqa: E402

REPO = vsmap.REPO
LIST = os.path.join(REPO, "configs", "overlays.txt")
RR = os.path.join(REPO, "external", "rood-reverse")
EXTRA = os.path.join(REPO, "configs", "overlay_functions.txt")
CODE_TYPES = ("c", "asm", "hasm")


def extra_functions():
    """configs/overlay_functions.txt: ({module: {address, ...}} to add,
    {module: {address, ...}} to drop: lines '<OVERLAY>:-<address>')."""
    out, drop = {}, {}
    if not os.path.exists(EXTRA):
        return out, drop
    with open(EXTRA, encoding="utf-8-sig") as f:
        for line in f:
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            mod, _, addr = line.partition(":")
            if not addr:
                sys.exit(f"overlay_functions: want '<OVERLAY>:[-]<address>': {line}")
            addr = addr.strip()
            into = drop if addr.startswith("-") else out
            a = int(addr[1:] if addr.startswith("-") else addr, 16)
            if a % 4:
                sys.exit(f"overlay_functions: misaligned address: {line}")
            into.setdefault(mod.strip(), set()).add(a)
    both = [f"{m}:0x{a:08X}" for m in out for a in out[m] & drop.get(m, set())]
    if both:
        sys.exit("overlay_functions: both added and dropped: " + ", ".join(both))
    return out, drop


def wanted_modules():
    """Modules listed in configs/overlays.txt. A line with a glob (`PLG*`)
    takes every matching module in tools/vsmap.py, in name order."""
    out = []
    if os.path.exists(LIST):
        for line in open(LIST, encoding="utf-8"):
            line = line.split("#")[0].strip().upper()
            if not line:
                continue
            names = (sorted(m for m in vsmap.OVERLAYS if fnmatch.fnmatchcase(m, line))
                     if any(c in line for c in "*?[") else [line])
            out += [m for m in names if m not in out]
    return out


def dedupe_identical(modules, images):
    """Drop modules whose file is byte-identical to an earlier one at the same
    base (many PLG numbers are copies: PLG044 = PLG048 = PLG083 = ...).
    Dispatch picks code by the bytes in RAM, so one copy serves all of them.
    Returns (kept modules, {kept: [dropped aliases]})."""
    seen, kept, aliases = {}, [], {}
    for mod in modules:
        if mod not in images:
            kept.append(mod)
            continue
        data, base = images[mod]
        key = (base, hashlib.sha1(data).digest())
        if key in seen:
            aliases[seen[key]].append(mod)
        else:
            seen[key] = mod
            aliases[mod] = []
            kept.append(mod)
    return kept, aliases


def splat_code_ranges(module):
    """Code ranges from rood-reverse's splat config, or None if there is none."""
    try:
        import import_symbols
    except ImportError:
        return None
    path, base = vsmap.OVERLAYS[module]
    cfg = os.path.join(RR, "config", *path.split("/"), "splat.yaml")
    if not os.path.exists(cfg):
        hits = glob.glob(os.path.join(RR, "config", "*", os.path.basename(path), "splat.yaml"))
        if not hits:
            return None
        cfg = hits[0]
    _, segs = import_symbols.parse_splat(cfg)
    size = os.path.getsize(os.path.join(vsmap.EXTRACTED, path))
    end = base + size
    ranges = []
    for k, (a, t, _) in enumerate(segs):
        if t in CODE_TYPES:
            hi = segs[k + 1][0] if k + 1 < len(segs) else end
            lo, hi = max(a, base), min(hi, end)
            if lo < hi:
                if ranges and ranges[-1][1] == lo:
                    ranges[-1] = (ranges[-1][0], hi)
                else:
                    ranges.append((lo, hi))
    return ranges


def jal_targets(data, base):
    n = len(data) // 4
    for i, w in enumerate(struct.unpack_from(f"<{n}I", data)):
        if w >> 26 == 3:
            pc = base + i * 4
            yield ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)


def tail_jumps(data, base):
    """(source, target) of every `j` and unconditional branch (`b` = beq
    zero,zero / bgez zero) in the module."""
    n = len(data) // 4
    for i, w in enumerate(struct.unpack_from(f"<{n}I", data)):
        pc = base + i * 4
        if w >> 26 == 2:
            yield pc, ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
        elif w >> 16 in (0x1000, 0x0401):
            off = w & 0xFFFF
            off = off - 0x10000 if off & 0x8000 else off
            yield pc, (pc + 4 + off * 4) & 0xFFFFFFFF


def cross_function_jumps(data, base, funcs, inside, ranges):
    """Targets of jumps that leave their own function for the middle of
    another one: BATTLE's shared epilogues (0x800E72C8 `b 0x800DB888`,
    0x800E7690 `j 0x800DB89C`). The recompiler turns such a jump into a tail
    call, so its target must be a function entry; the function it lands in
    then falls through into it."""
    starts = sorted(funcs)

    def owner(a):
        k = bisect.bisect_right(starts, a) - 1
        return starts[k] if k >= 0 else None

    # Only jumps in code the functions really run: a table word in a module
    # without a splat config can decode as `j` (MENUF 0x80109228 `j
    # 0x801043C0` is data; splitting there cut 0x8010412C from its epilogue).
    mod = dispatch_targets.Module("", base, data, sorted(ranges))
    live = mod.reach(starts)
    cands = {t for pc, t in tail_jumps(data, base)
             if inside(pc) and pc in live and inside(t) and t % 4 == 0 and t not in funcs
             and owner(t) is not None and owner(pc) != owner(t)}

    # A start is only safe if nothing after it jumps back above it inside the
    # same function: such a branch (a loop) would leave its function and
    # become a dispatch into the middle of another one. Rejected candidates
    # are reported, so a bad start shows up at build time, not as a miss.
    n = len(data) // 4
    words = struct.unpack_from(f"<{n}I", data)
    out = set()
    for t in sorted(cands):
        lo = owner(t)
        k = bisect.bisect_right(starts, t)
        hi = starts[k] if k < len(starts) else base + len(data)
        back = None
        for a in range(t, hi, 4):
            w = words[(a - base) // 4]
            op = w >> 26
            if op == 2 or op == 3:
                tgt = ((a + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            elif op in (1, 4, 5, 6, 7, 0x14, 0x15, 0x16, 0x17):
                off = w & 0xFFFF
                tgt = (a + 4 + ((off - 0x10000) if off & 0x8000 else off) * 4) & 0xFFFFFFFF
            else:
                continue
            if op != 3 and lo <= tgt < t:
                back = (a, tgt)
                break
        if back:
            print(f"# gen_overlays: not splitting at 0x{t:08X}: 0x{back[0]:08X} branches "
                  f"back to 0x{back[1]:08X}", file=sys.stderr)
        else:
            out.add(t)
    return out


SMC_ALU_IMM = {0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E}  # addi(u) slti(u) andi ori xori


def smc_immediates(data, base, inside):
    """Code words whose 16-bit immediate the module rewrites at run time.

    BATTLE's map renderer stores clip bounds straight into its own `slti` /
    `sltiu` instructions (setters at 0x80098194 and 0x800981B8 `sh` into
    0x80097590, 0x80098024..0x800980D4, ...). Found as halfword stores to an
    address formed by `lui`/`addiu` that lands on the immediate (low half) of
    an I-type ALU instruction in a code range. Anything else that stores into
    code is reported, because the recompiler cannot follow it."""
    n = len(data) // 4
    w = struct.unpack_from(f"<{n}I", data)
    found, odd = set(), set()
    for i, x in enumerate(w):
        if x >> 26 != 0x0F:
            continue
        rt, val = (x >> 16) & 31, (x & 0xFFFF) << 16
        for j in range(i + 1, min(i + 60, n)):
            y = w[j]
            op, rs, rtj = y >> 26, (y >> 21) & 31, (y >> 16) & 31
            imm = ((y & 0xFFFF) ^ 0x8000) - 0x8000
            if op == 0x09 and rs == rt and rtj == rt:
                val = (val + imm) & 0xFFFFFFFF
                continue
            if op in (0x28, 0x29, 0x2B) and rs == rt:
                a = (val + imm) & 0xFFFFFFFF
                if inside(a):
                    k = ((a & ~3) - base) >> 2  # w drops a trailing partial word
                    target = w[k] if base <= a and k < len(w) else 0
                    if op == 0x29 and a % 4 == 0 and target >> 26 in SMC_ALU_IMM:
                        found.add(a)
                    else:
                        odd.add((base + j * 4, a))
                continue
            if rtj == rt and op in (0x0F, 0x09, 0x0D, 0x23, 0x21, 0x25, 0x24, 0x20, 0x0C,
                                    0x0A, 0x0B, 0x0E, 0x08, 0x22, 0x26):
                break
            if op == 0 and (y >> 11) & 31 == rt:
                break
            if op in (2, 3) or (op == 0 and (y & 0x3F) in (8, 9)):
                break
    for pc, a in sorted(odd):
        print(f"# gen_overlays: WARNING store at 0x{pc:08X} writes code at 0x{a:08X} "
              "(not an ALU immediate; not handled)", file=sys.stderr)
    return sorted(found)


# EFFPURGE.BIN picks the effect plugin and hands BATTLE its entry points
# (rood-reverse names, CC0): effect N is EFFECT/PLG<N>.BIN, and its entries are
# effectEntryPoints[effectEntryPointIndices[N] .. [N+1]), absolute addresses
# (0 = unused), copied into BATTLE's effectRenderers (0x800F56A8) and called
# with jalr (0x800CF6E4 init, 0x800CEE24 per frame, ...). No jal names them.
EFF_ENTRY_INDICES = 0x800FCE3C  # u16[]
EFF_ENTRY_POINTS = 0x800FD15C   # u32[]


def effect_entry_points(images):
    """{"PLG###": {entry address, ...}} from EFFPURGE's tables."""
    if "EFFPURGE" not in images:
        return {}
    data, base = images["EFFPURGE"]
    if len(data) < EFF_ENTRY_POINTS - base + 4:
        sys.exit(f"EFFPURGE is {len(data)} bytes: too short for its entry-point tables "
                 "(another disc version?)")
    n_idx = (EFF_ENTRY_POINTS - EFF_ENTRY_INDICES) // 2
    n_ptr = (len(data) - (EFF_ENTRY_POINTS - base)) // 4
    idx = struct.unpack_from(f"<{n_idx}H", data, EFF_ENTRY_INDICES - base)
    ptr = struct.unpack_from(f"<{n_ptr}I", data, EFF_ENTRY_POINTS - base)
    out = {}
    for n in range(n_idx - 1):
        lo, hi = idx[n], idx[n + 1]
        if lo < hi <= n_ptr:
            got = {p for p in ptr[lo:hi] if p}
            if got:
                out[f"PLG{n:03d}"] = got
    return out


JR_RA = 0x03E00008


def follows_return(data, base, addr):
    """True if `addr` comes right after a `jr ra` and its delay slot,
    allowing zero-word padding in between."""
    word = lambda k: struct.unpack_from("<I", data, k * 4)[0]  # noqa: E731
    idx = (addr - base) // 4
    k = idx - 1
    while k >= 0 and word(k) == 0:
        k -= 1
    if k < 0:
        return False
    # k is the last non-zero word before addr. Either it is the delay slot
    # and `jr ra` sits before it, or the delay slot was a nop swallowed by the
    # zero run and k is the `jr ra` itself. Never accept `addr` as the delay
    # slot of a `jr ra` right before it: that word belongs to the return.
    if k >= 1 and word(k - 1) == JR_RA:
        return True
    return word(k) == JR_RA and k < idx - 1


def overlay_tables(modules):
    images = {"BOOT": vsmap.load_module("BOOT")}
    for name in vsmap.OVERLAYS:
        try:
            images[name] = vsmap.load_module(name)
        except FileNotFoundError:
            pass
    # Calls that leave their own module: targets in another module's range.
    external = set()
    extra, notfuncs = extra_functions()
    unknown = sorted((set(extra) | set(notfuncs)) - set(modules))
    if unknown:
        sys.exit("overlay_functions: not in configs/overlays.txt: " + ", ".join(unknown))
    for name, (data, base) in images.items():
        for t in jal_targets(data, base):
            if not (base <= t < base + len(data)):
                external.add(t)

    entries = effect_entry_points(images)
    modules, aliases = dedupe_identical(modules, images)
    dropped = sorted(a for v in aliases.values() for a in v if a in extra or a in notfuncs)
    if dropped:
        sys.exit("overlay_functions: list identical modules under their first copy: "
                 + ", ".join(f"{a} -> {k}" for k, v in aliases.items() for a in v
                             if a in dropped))

    out, report = [], []
    for mod in modules:
        if mod not in images:
            report.append(f"{mod}: not extracted, skipped")
            continue
        data, base = images[mod]
        path, _ = vsmap.OVERLAYS[mod]
        ranges = splat_code_ranges(mod)
        if not ranges:
            report.append(f"{mod}: WARNING no splat config (external/rood-reverse missing?); "
                          "compiling the whole file, data included")
            ranges = [(base, base + len(data))]
        inside = lambda a: any(lo <= a < hi for lo, hi in ranges)  # noqa: E731
        funcs = {a for m in [mod] + aliases.get(mod, []) for a in vsmap.symbols(m) if inside(a)}
        # The module's own jal targets (the symbol import keeps heuristic
        # starts only inside C files, missing hand-written asm like MDEC).
        funcs |= {t for t in jal_targets(data, base) if inside(t)}
        # A call from another module into this slot is meant for whichever
        # overlay is resident, so it only marks a start here if this module's
        # own bytes agree: the target follows `jr ra` + delay slot (allowing
        # zero padding), or opens a code range.
        funcs |= {t for t in external if inside(t) and
                  (any(t == lo for lo, _ in ranges) or follows_return(data, base, t))}
        listed = extra.get(mod, set())
        bad = [a for a in listed if not inside(a)]
        if bad:
            sys.exit(f"overlay_functions: {mod} " + ", ".join(f"0x{a:08X}" for a in bad)
                     + " outside its code ranges")
        funcs |= listed
        # Effect plugins: the entry points EFFPURGE gives BATTLE.
        plg = {a for m in [mod] + aliases.get(mod, []) for a in entries.get(m, ())}
        bad = sorted(a for a in plg if not inside(a) or a % 4)
        if bad:
            sys.exit(f"{mod}: effect entry point(s) outside its code: "
                     + ", ".join(f"0x{a:08X}" for a in bad))
        funcs |= plg
        # Starts the symbol import or a `jal` word in data got wrong.
        stale = notfuncs.get(mod, set()) - funcs
        if stale:
            sys.exit(f"overlay_functions: {mod} " + ", ".join(f"-0x{a:08X}" for a in sorted(stale))
                     + " is not a function start anyway")
        funcs -= notfuncs.get(mod, set())
        funcs = {a for a in funcs if a % 4 == 0}
        tails = cross_function_jumps(data, base, funcs, inside, ranges)
        smc = smc_immediates(data, base, inside)
        funcs = sorted(funcs | tails)
        rel = os.path.relpath(os.path.join(vsmap.EXTRACTED, path),
                              os.path.join(REPO, "generated")).replace("\\", "/")
        same = aliases.get(mod, [])
        lines = ([f"# Also serves {', '.join(same)} (byte-identical files)"] if same else []) + [
            "[[overlays]]",
            f'name = "{mod}"',
            f"ram_base = 0x{base:08X}",
            f"size = {len(data)}",
            f'binary_path = "{rel}"',
            "code_ranges = [" + ", ".join(f"[0x{lo:08X}, 0x{hi:08X}]" for lo, hi in ranges) + "]",
            "smc_immediates = [" + ", ".join(f"0x{x:08X}" for x in smc) + "]",
            "functions = [",
        ]
        for k in range(0, len(funcs), 8):
            lines.append("  " + ", ".join(f"0x{a:08X}" for a in funcs[k:k + 8]) + ",")
        lines.append("]")
        out.append("\n".join(lines) + "\n")
        code = sum(hi - lo for lo, hi in ranges)
        report.append(f"{mod}: {len(funcs)} functions ({len(tails)} cross-function jump targets, "
                      f"{len(smc)} self-modified immediates), "
                      f"{code // 1024} KB code in {len(ranges)} range(s)")
    return "\n".join(out), report


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("modules", nargs="*", help="default: configs/overlays.txt")
    a = ap.parse_args()
    text, report = overlay_tables([m.upper() for m in a.modules] or wanted_modules())
    print(text)
    for r in report:
        print("# " + r, file=sys.stderr)


if __name__ == "__main__":
    main()
