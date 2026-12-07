"""List code addresses the game can reach through dispatch that are not entries.

The recompiled code reaches code through the runtime dispatcher when the
original jumps through a register: a function pointer, a `jr $ra` whose $ra
was built by hand, a cross-function `j`/branch. Dispatch only knows the
function entries in generated/recompiled_out.cpp, so any other target is an
"[DISPATCH] Unknown target" at run time. This scans the boot EXE and every
recompiled overlay for the patterns that make such targets:

  ra-const   `lui ra` + `addiu/ori ra, ra` (a hand-made return address)
  la-code    `lui rX` + `addiu/ori rY, rX` of a code address into another
             register (function pointer / continuation)
  data-ptr   a data word that points into code
  ra-adjust  `addiu ra, ra, N` without a `lui ra` (return skips N bytes)
  jalr-rd    `jalr rd, rs` with rd != ra (return address in another register)
  xfer       a `j`/branch out of its function into another one's middle

"Code" is what a walk from the entries reaches (fall-through, branches, `j`,
switch tables), so data inside a code range is not scanned as instructions.
A target counts only if it decodes as code and is either reached or sits
right after an unconditional transfer (a function nothing calls directly).
Not listed, only counted: switch-table cases (runs of 2+ data words into one
function) and targets inside the referencing function (the recompiler
resolves those locally: computed jumps, $ra resume points).

Usage:  python -I tools/dispatch_targets.py [--module NAME]
        (after tools/regen.py: reads generated/vagrant_story_recomp.toml and
        generated/recompiled_out.cpp)
"""
import argparse
import bisect
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vsmap  # noqa: E402

REPO = vsmap.REPO
TOML = os.path.join(REPO, "generated", "vagrant_story_recomp.toml")
CPP = os.path.join(REPO, "generated", "recompiled_out.cpp")


def merge(ranges):
    out = []
    for lo, hi in sorted(r for r in ranges if r[1] > r[0]):
        if out and lo <= out[-1][1]:
            out[-1] = (out[-1][0], max(out[-1][1], hi))
        else:
            out.append((lo, hi))
    return out


def load_config():
    """Modules from the generated TOML: name -> dict(base, data, code ranges)."""
    import tomllib
    with open(TOML, "rb") as f:
        cfg = tomllib.load(f)
    mods = {}
    data, base = vsmap.load_module("BOOT")
    mods["BOOT"] = dict(base=base, data=data, code=[(base, base + len(data))])
    for ov in cfg.get("overlays", []):
        path = os.path.normpath(os.path.join(REPO, "generated", ov["binary_path"]))
        if not os.path.exists(path):
            continue
        b = ov["ram_base"]
        with open(path, "rb") as f:
            d = f.read()[: ov["size"]]
        code = [tuple(r) for r in ov.get("code_ranges", [])] or [(b, b + len(d))]
        mods[ov["name"]] = dict(base=b, data=d, code=merge(code))
    return mods


def load_entries():
    """Dispatchable entries from recompiled_out.cpp: {'BOOT': set, overlay: set}."""
    ent = {"BOOT": set()}
    main = re.compile(r"recomp_func_table\[0x([0-9A-F]{8})\]")
    ovl = re.compile(r'^\s*\{ 0x([0-9A-F]{8})u, overlay_\w+, \d+u, .*?"(\w+)",')
    with open(CPP, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = main.search(line)
            if m:
                ent["BOOT"].add(int(m.group(1), 16))
                continue
            m = ovl.match(line)
            if m:
                ent.setdefault(m.group(2), set()).add(int(m.group(1), 16))
    return ent


def emitted_misses(ents):
    """Constant dispatch targets in recompiled_out.cpp (branch/`j` out of a
    function, $ra resume elsewhere) that are not an entry of the dispatching
    function's module or of BOOT: [(module, target, [functions])]."""
    fn_re = re.compile(r"^void (\w+)\(uint8_t\* rdram, recomp_context\* ctx\) \{")
    d_re = re.compile(r"recomp_dispatch\(rdram, ctx, 0x([0-9A-Fa-f]{8})u?\)")
    miss, cur = {}, None
    with open(CPP, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = fn_re.match(line)
            if m:
                cur = m.group(1)
                continue
            for t in d_re.findall(line):
                t = int(t, 16)
                m = re.match(r"overlay_(\w+?)__[0-9A-F]{8}$", cur or "")
                mod = m.group(1) if m else "BOOT"
                if t in ents.get(mod, ()) or t in ents["BOOT"]:
                    continue
                miss.setdefault((mod, t), set()).add(cur)
    return [(mod, t, sorted(fs)) for (mod, t), fs in sorted(miss.items())]


def in_ranges(ranges, a):
    i = bisect.bisect_right(ranges, (a, 0xFFFFFFFF)) - 1
    return i >= 0 and ranges[i][0] <= a < ranges[i][1]


def fields(w):
    return dict(op=w >> 26, rs=(w >> 21) & 31, rt=(w >> 16) & 31, rd=(w >> 11) & 31,
                fn=w & 63, imm=w & 0xFFFF, simm=(w & 0xFFFF) - ((w & 0x8000) << 1),
                tgt=w & 0x3FFFFFF)


def writes(w, reg):
    """True if `w` writes GPR `reg` (non-zero)."""
    if reg == 0:
        return False
    f = fields(w)
    op = f["op"]
    if op == 0:
        return f["rd"] == reg and f["fn"] not in (0x08, 0x0C, 0x0D, 0x11, 0x13, 0x18, 0x19, 0x1A, 0x1B)
    if op == 3:
        return reg == 31
    if op == 1:
        return reg == 31 and bool(f["rt"] & 0x10)
    if 0x08 <= op <= 0x0F or 0x20 <= op <= 0x26:
        return f["rt"] == reg
    if op in (0x10, 0x12):
        return f["rs"] in (0, 2) and f["rt"] == reg
    return False


def is_branch(w):
    f = fields(w)
    return f["op"] in (4, 5, 6, 7) or (f["op"] == 1 and f["rt"] in (0, 1, 0x10, 0x11))


def is_uncond(w):
    f = fields(w)
    return (f["op"] == 2 or (f["op"] == 0 and f["fn"] == 8)
            or (f["op"] == 4 and f["rs"] == 0 and f["rt"] == 0)
            or (f["op"] == 1 and f["rt"] == 1 and f["rs"] == 0))


SPECIAL_OK = ({0x00, 0x02, 0x03, 0x04, 0x06, 0x07, 0x08, 0x09, 0x0C, 0x0D, 0x10, 0x11,
               0x12, 0x13, 0x18, 0x19, 0x1A, 0x1B, 0x2A, 0x2B} | set(range(0x20, 0x28)))
OP_OK = set(range(0x02, 0x10)) | {0x10, 0x12} | set(range(0x20, 0x27)) | {0x28, 0x29, 0x2B, 0x2A, 0x2E, 0x32, 0x3A}


def valid(w):
    f = fields(w)
    if f["op"] == 0:
        return f["fn"] in SPECIAL_OK
    if f["op"] == 1:
        return f["rt"] in (0, 1, 0x10, 0x11)
    return f["op"] in OP_OK


def looks_like_code(word, t, limit=256):
    """Valid instructions from t to its first unconditional transfer (+ delay
    slot), and not just a run of nops."""
    nonzero = False
    for k in range(limit):
        w = word(t + 4 * k)
        if w is None or not valid(w):
            return False
        nonzero |= w != 0
        if is_uncond(w):
            w2 = word(t + 4 * k + 4)
            return nonzero and w2 is not None and valid(w2)
    return nonzero


JR_RA = 0x03E00008
SCRATCH = {1} | set(range(4, 16)) | {24, 25}  # at, a0-a3, t0-t9: dead after a return


def harmless_slot(w):
    """The delay slot of a `jr ra` that the dispatcher's trampoline (a bare
    return for a target holding `jr ra`) may skip: a nop, or an ALU write to a
    register the caller cannot rely on after a return."""
    if w is None:
        return False
    if w == 0:
        return True
    f = fields(w)
    if 0x08 <= f["op"] <= 0x0F:
        return f["rt"] in SCRATCH
    if f["op"] == 0 and f["fn"] in SPECIAL_OK and f["fn"] not in (8, 9, 0x0C, 0x0D):
        return f["rd"] in SCRATCH and f["fn"] not in (0x11, 0x13, 0x18, 0x19, 0x1A, 0x1B)
    return False


class Module:
    def __init__(self, name, base, data, code):
        self.name, self.base, self.data, self.code = name, base, data, code
        self.n = len(data) // 4
        self.words = struct.unpack_from(f"<{self.n}I", data)

    def word(self, a):
        k = (a - self.base) >> 2
        if a & 3 or not 0 <= k < self.n:
            return None
        return self.words[k]

    def reach(self, seeds):
        """Words reached from `seeds` by fall-through, branches and `j`/`jal`."""
        seen = set()
        todo = [s for s in seeds if self.word(s) is not None and in_ranges(self.code, s)]
        while todo:
            a = todo.pop()
            while a not in seen and in_ranges(self.code, a):
                w = self.word(a)
                if w is None or not valid(w):
                    break
                seen.add(a)
                f = fields(w)
                if f["op"] in (2, 3):
                    todo.append((a & 0xF0000000) | (f["tgt"] << 2))
                elif is_branch(w):
                    todo.append((a + 4 + (f["simm"] << 2)) & 0xFFFFFFFF)
                if is_uncond(w):
                    if self.word(a + 4) is not None and valid(self.word(a + 4)):
                        seen.add(a + 4)
                    break
                a += 4
        return seen


class Space:
    def __init__(self, mods, ents):
        self.m = {k: Module(k, v["base"], v["data"], v["code"]) for k, v in mods.items()}
        self.ents = {k: ents.get(k, set()) for k in self.m}
        self.sorted = {k: sorted(v) for k, v in self.ents.items()}
        self.reached, self.jr_cache = {}, {}
        for k, mod in self.m.items():
            r = mod.reach(self.ents[k])
            # switch tables (in unreached words) seed their cases
            seeds = {w for run in self.ptr_runs(k, r) for site, w in run
                     if site in self.switch_cases(k, run)}
            self.reached[k] = r | mod.reach(seeds - r)

    def code_mod(self, a, home):
        """`home` or BOOT, whichever's code ranges cover `a` (home first)."""
        for k in (home, "BOOT"):
            if k in self.m and in_ranges(self.m[k].code, a):
                return k
        return None

    def owner(self, k, a):
        s = self.sorted[k]
        i = bisect.bisect_right(s, a) - 1
        return s[i] if i >= 0 else None

    def ptr_runs(self, k, reached):
        """Runs of consecutive unreached words of module k that point into code."""
        mod, runs, prev = self.m[k], [], None
        for i, w in enumerate(mod.words):
            pc = mod.base + 4 * i
            if pc in reached or w & 3 or not 0x80010000 <= w < 0x80200000 or not self.code_mod(w, k):
                continue
            if prev == pc - 4:
                runs[-1].append((pc, w))
            else:
                runs.append([(pc, w)])
            prev = pc
        return runs

    def has_jr(self, k, f):
        """Function `f` of module k has a `jr` through a register other than $ra."""
        if f not in self.jr_cache:
            mod, s = self.m[k], self.sorted[k]
            i = bisect.bisect_right(s, f)
            end = s[i] if i < len(s) else mod.base + 4 * mod.n
            self.jr_cache[f] = any(
                (w := mod.word(a)) is not None and w & 0xFC00003F == 8 and (w >> 21) & 31 != 31
                for a in range(f, min(end, f + 0x8000), 4))
        return self.jr_cache[f]

    def switch_cases(self, k, run):
        """Words of `run` that are switch cases: another word of the run lands
        in the same function of module k, and that function has a `jr rX`."""
        owners = {}
        for site, w in run:
            if self.code_mod(w, k) == k:
                owners.setdefault(self.owner(k, w), []).append(site)
        out = set()
        for f, sites in owners.items():
            if f is not None and len(sites) >= 2 and self.has_jr(k, f):
                out.update(sites)
        return out

    def at_boundary(self, k, t):
        mod, a = self.m[k], t - 4
        while mod.word(a) == 0:
            a -= 4
        return any(mod.word(b) is not None and is_uncond(mod.word(b)) for b in (a, a - 4))

    def missing(self, t, home):
        """(module, why) if t is code in `home` or BOOT and not an entry there."""
        k = self.code_mod(t, home) if not t & 3 else None
        if k is None or t in self.ents[k]:
            return None
        if not looks_like_code(self.m[k].word, t):
            return None
        if self.m[k].word(t) == JR_RA and harmless_slot(self.m[k].word(t + 4)):
            return None  # the dispatcher's `jr ra` trampoline returns
        if t in self.reached[k]:
            return k, "mid-code"
        if self.at_boundary(k, t):
            return k, "unreached, after a transfer"
        return None


def scan(sp, only=None):
    hits, stats = [], {}

    def bump(key):
        stats[key] = stats.get(key, 0) + 1

    for k, mod in sp.m.items():
        if only and k != only:
            continue
        reached = sp.reached[k]
        for pc in sorted(reached):
            w = mod.word(pc)
            f = fields(w)
            # lui rX + addiu/ori rY, rX
            if f["op"] == 0x0F:
                rx, hi = f["rt"], f["imm"] << 16
                for j in range(1, 17):
                    w2 = mod.word(pc + 4 * j)
                    if w2 is None:
                        break
                    g = fields(w2)
                    if g["op"] in (0x08, 0x09, 0x0D) and g["rs"] == rx:
                        t = (hi | g["imm"]) if g["op"] == 0x0D else (hi + g["simm"]) & 0xFFFFFFFF
                        kind = "ra-const" if g["rt"] == 31 else "la-code"
                        ms = sp.missing(t, k)
                        if ms and ms[0] == k and sp.owner(k, t) == sp.owner(k, pc):
                            bump(kind + " inside its own function")
                        elif ms:
                            hits.append((kind, k, pc, t, f"{ms[0]} r{g['rt']}, {ms[1]}"))
                        break
                    if writes(w2, rx) or (j > 1 and is_uncond(mod.word(pc + 4 * j - 4))):
                        break
            # addiu ra, ra, N without a `lui ra` before it
            if f["op"] == 0x09 and f["rs"] == 31 and f["rt"] == 31:
                if not any(mod.word(pc - 4 * j) is not None
                           and fields(mod.word(pc - 4 * j))["op"] == 0x0F
                           and fields(mod.word(pc - 4 * j))["rt"] == 31 for j in range(1, 17)):
                    hits.append(("ra-adjust", k, pc, None, f"ra += {f['simm']}"))
            # jalr rd, rs with rd != ra
            if f["op"] == 0 and f["fn"] == 9 and f["rd"] not in (0, 31):
                t = pc + 8
                hits.append(("jalr-rd", k, pc, t if sp.missing(t, k) else None, f"rd=r{f['rd']}"))
            # j / branch out of its function into another one's middle
            t = None
            if f["op"] == 2:
                t = (pc & 0xF0000000) | (f["tgt"] << 2)
            elif is_branch(w):
                t = (pc + 4 + (f["simm"] << 2)) & 0xFFFFFFFF
            if t is not None:
                ms = sp.missing(t, k)
                if ms and not (ms[0] == k and sp.owner(k, t) == sp.owner(k, pc)):
                    hits.append(("xfer", k, pc, t, f"{ms[0]}, {ms[1]}"))
        # data words pointing into code
        for run in sp.ptr_runs(k, reached):
            cases = sp.switch_cases(k, run)
            for site, w in run:
                ms = sp.missing(w, k)
                if not ms:
                    continue
                if site in cases:
                    bump("data-ptr switch-table case")
                else:
                    hits.append(("data-ptr", k, site, w, f"{ms[0]}, {ms[1]}"))
    return hits, stats


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--module", help="scan one module (BOOT or an overlay)")
    args = ap.parse_args()
    ents = load_entries()
    sp = Space(load_config(), ents)
    hits, stats = scan(sp, args.module)
    # Constant dispatches the emitter made that miss, and that a reached
    # branch/`j`/$ra constant really takes (the rest come from data that the
    # emitter decoded as instructions inside a function body).
    real = {(k, t) for kind, k, _, t, _ in hits if kind in ("xfer", "ra-const")}
    em = [e for e in emitted_misses(ents) if not args.module or e[0] == args.module]
    shown = 0
    for mod, t, fs in em:
        if (mod, t) in real:
            shown += 1
            print(f"emitted    {mod:9} 0x{t:08X}  dispatched by {', '.join(fs[:3])}")
    print(f"emitted: {len(em)} constant dispatch targets are not entries; {shown} of them "
          "taken by reached code (listed)\n")
    kinds = {}
    for kind, k, site, t, note in sorted(hits, key=lambda h: (h[0], h[1], h[2])):
        kinds[kind] = kinds.get(kind, 0) + 1
        ts = f"0x{t:08X}" if t is not None else "-"
        print(f"{kind:10} {k:9} 0x{site:08X} -> {ts}  {note}")
    print("\nsummary:", ", ".join(f"{a} {b}" for a, b in sorted(kinds.items())) or "none")
    for a, b in sorted(stats.items()):
        print(f"  not listed: {b} {a}")


if __name__ == "__main__":
    main()
