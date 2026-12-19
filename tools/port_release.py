#!/usr/bin/env python3
"""Port the USA build's hook/address metadata to another Vagrant Story release.

Reads the USA boot EXE and overlays (extracted/) and another release's
(extracted/<serial>/, from tools/extract_disc.py), finds each USA address's
counterpart by signature matching, and writes generated/<serial>.toml:
addresses and names only (the game-data rule), never code or fingerprints.

What gets ported (docs/notes/international.md):
  * the interpreter's metadata from generated/vagrant_story_recomp.toml:
    PsyQ HLE replacements, idle loops, pump-only yields, guarded patches
    (kept only where the release has the expected word), and the entry hooks
    configs/release_addresses.toml [hooks] lists as portable;
  * the named addresses in configs/release_addresses.toml.
Anything that doesn't match uniquely is left out and listed under
[unported]: the runtime then keeps that feature off on that release.

Matching. Instruction words are compared with the fields that move between
builds masked out: j/jal targets, lui immediates, and the immediates of
addiu/ori/loads/stores whose base isn't $zero or $sp (the low half of an
address). A window of words around the address must occur exactly once in
the same module of the other release. Data addresses are recovered from the
lui/lo pairs that build them in matched code, by vote.

  python -I tools/port_release.py SLES-02754          # one release
  python -I tools/port_release.py --all               # every extracted/<serial>/
  python -I tools/port_release.py SLPS-02377 --coverage   # function-match census
"""
import argparse
import collections
import os
import sys
import tomllib

import numpy as np

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
US_META = os.path.join(REPO, "generated", "vagrant_story_recomp.toml")
NAMES = os.path.join(REPO, "configs", "release_addresses.toml")
EXTRACTED = os.path.join(REPO, "extracted")

# Releases the port knows (configs/vagrant_story_dumps.toml has their hashes).
RELEASES = {
    "SLUS-01040": ("us", "Vagrant Story (USA)", "ntsc", "en"),
    "SLES-02754": ("eu", "Vagrant Story (Europe)", "pal", "en"),
    "SLES-02755": ("fr", "Vagrant Story (France)", "pal", "fr"),
    "SLES-02756": ("de", "Vagrant Story (Germany)", "pal", "de"),
    "SLPS-02377": ("jp", "Vagrant Story (Japan)", "ntsc", "ja"),
}
OVL_BASES = (0x80068800, 0x800F9800, 0x80102800)

# ---------------------------------------------------------------- modules


class Module:
    def __init__(self, name, base, words):
        self.name, self.base, self.words = name, base, words
        self.masked = mask(words)

    def word(self, addr):
        i = (addr - self.base) // 4
        return int(self.words[i]) if 0 <= i < len(self.words) else None


def load_exe(path):
    data = open(path, "rb").read()
    t_addr = int.from_bytes(data[0x18:0x1C], "little")
    t_size = int.from_bytes(data[0x1C:0x20], "little")
    body = data[0x800:0x800 + t_size]
    body += b"\0" * (-len(body) % 4)
    return t_addr, np.frombuffer(body, dtype="<u4").astype(np.uint32)


def load_bin(path):
    data = open(path, "rb").read()
    data += b"\0" * (-len(data) % 4)
    return np.frombuffer(data, dtype="<u4").astype(np.uint32)


def exe_name(root):
    cnf = open(os.path.join(root, "SYSTEM.CNF"), "rb").read().decode("ascii", "replace")
    for line in cnf.splitlines():
        if line.strip().upper().startswith("BOOT"):
            return line.split("\\")[-1].split(";")[0].strip()
    raise SystemExit(f"{root}: no BOOT line in SYSTEM.CNF")


def serial_of(exe):
    # "SLES_027.54" -> "SLES-02754"
    return exe.replace("_", "-").replace(".", "")


def mask(w):
    w = w.astype(np.uint32)
    op = w >> 26
    rs = (w >> 21) & 31
    out = w.copy()
    jump = (op == 2) | (op == 3)
    out[jump] &= np.uint32(0xFC000000)
    lui = op == 0x0F
    out[lui] &= np.uint32(0xFFFF0000)
    mem = ((op >= 0x20) & (op <= 0x2E)) | (op == 0x32) | (op == 0x3A)
    imm_addr = (op == 0x09) | (op == 0x0D) | mem
    lowhalf = imm_addr & (rs != 0) & (rs != 29)
    out[lowhalf] &= np.uint32(0xFFFF0000)
    return out


def release_overlay_base(path, us_base):
    """The RAM base of another release's overlay. Most match the USA build's;
    the Japanese ones sit 0x800 higher (found by tools/find_overlay_base.py's
    jal-to-prologue vote). Only a confident vote within 0x4000 of the USA
    base replaces it."""
    sys.path.insert(0, os.path.join(REPO, "tools"))
    import find_overlay_base
    _, base, score, in_range, _ = find_overlay_base.analyse(path)
    if base is None or not in_range or score / in_range < 0.4 or abs(base - us_base) > 0x4000:
        return us_base
    return base


def load_modules(root, us_meta, exe):
    """BOOT plus every overlay of the USA metadata that `root` also has."""
    base, words = load_exe(os.path.join(root, exe))
    mods = {"BOOT": Module("BOOT", base, words)}
    for o in us_meta["overlays"]:
        rel = o["binary_path"].split("extracted/", 1)[1]
        p = os.path.join(root, rel)
        if os.path.exists(p):
            base = o["ram_base"]
            if root != EXTRACTED:
                base = release_overlay_base(p, base)
            mods[o["name"]] = Module(o["name"], base, load_bin(p))
    return mods


def overlay_path(us_meta, name):
    for o in us_meta["overlays"]:
        if o["name"] == name:
            return o["binary_path"].split("extracted/", 1)[1]
    return None


# ---------------------------------------------------------------- matching

FUNC_WINDOWS = [(0, 8), (0, 12), (0, 16), (0, 24), (0, 32), (0, 48), (0, 64)]
MID_WINDOWS = [(8, 8), (4, 12), (12, 12), (16, 16), (0, 16), (16, 0), (24, 24), (32, 32),
               (0, 32), (32, 0), (48, 48)]


def occurrences(hay, sig):
    n, L = len(hay), len(sig)
    if L == 0 or L > n:
        return np.array([], dtype=np.int64)
    cand = np.nonzero(hay[: n - L + 1] == sig[0])[0]
    for k in range(1, L):
        if len(cand) == 0:
            break
        cand = cand[hay[cand + k] == sig[k]]
    return cand


def port_code(us, rel, addr, windows=MID_WINDOWS):
    """The release address of USA instruction `addr`, or (None, reason)."""
    idx = (addr - us.base) // 4
    n = len(us.words)
    if not 0 <= idx < n:
        return None, "outside the module"
    seen_none = False
    for before, after in windows:
        lo, hi = max(0, idx - before), min(n, idx + after)
        if hi - lo < 4:
            continue
        sig = us.masked[lo:hi]
        if np.count_nonzero(sig) < 3:
            continue  # padding: matches anything
        occ = occurrences(rel.masked, sig)
        if len(occ) == 1:
            return rel.base + (int(occ[0]) + idx - lo) * 4, f"unique w{hi - lo}"
        if len(occ) == 0:
            seen_none = True
    return None, "code changed" if seen_none else "ambiguous"


def lo_value(w):
    imm = w & 0xFFFF
    op = w >> 26
    if op == 0x0D:  # ori: zero-extended
        return imm
    return imm - 0x10000 if imm & 0x8000 else imm


def data_refs(mod, target, limit=48):
    """(lui index, lo index) pairs in `mod` that build address `target`."""
    w = mod.words
    op = w >> 26
    hi_vals = {((target + 0x8000) >> 16) & 0xFFFF, (target >> 16) & 0xFFFF}
    luis = np.nonzero((op == 0x0F) & np.isin(w & 0xFFFF, list(hi_vals)))[0]
    out = []
    for i in luis:
        i = int(i)
        rt = (int(w[i]) >> 16) & 31
        hi = int(w[i]) & 0xFFFF
        for j in range(i + 1, min(i + 16, len(w))):
            x = int(w[j])
            xo = x >> 26
            if not (xo in (0x09, 0x0D) or 0x20 <= xo <= 0x2E or xo in (0x32, 0x3A)):
                # an instruction overwriting rt ends the pair
                if xo == 0 and ((x >> 11) & 31) == rt:
                    break
                if xo == 0x0F and ((x >> 16) & 31) == rt:
                    break
                continue
            if (x >> 21) & 31 != rt:
                if xo in (0x09, 0x0D) or 0x20 <= xo <= 0x26:
                    if ((x >> 16) & 31) == rt:
                        break  # rt reloaded
                continue
            if ((hi << 16) + lo_value(x)) & 0xFFFFFFFF == target:
                out.append((i, j))
            break
        if len(out) >= limit:
            break
    return out


def port_data(us, rel, target):
    votes = collections.Counter()
    refs = data_refs(us, target)
    for i, j in refs:
        a, _ = port_code(us, rel, us.base + i * 4)
        if a is None:
            continue
        ri = (a - rel.base) // 4
        rj = ri + (j - i)
        if not (0 <= ri < len(rel.words) and 0 <= rj < len(rel.words)):
            continue
        wi, wj = int(rel.words[ri]), int(rel.words[rj])
        ui, uj = int(us.words[i]), int(us.words[j])
        if (wi >> 16) != (ui >> 16) or (wj >> 16) != (uj >> 16):
            continue  # not the same lui/lo pair in the release
        votes[(((wi & 0xFFFF) << 16) + lo_value(wj)) & 0xFFFFFFFF] += 1
    if not votes:
        return None, f"no matched reference ({len(refs)} in USA)"
    (best, n), *rest = votes.most_common()
    total = sum(votes.values())
    if n * 4 < total * 3:
        return None, f"references disagree ({dict(votes)})"
    return best, f"{n}/{total} refs"


def module_for(addr, us_mods, hint=None):
    if hint:
        return [hint]
    if addr < OVL_BASES[0]:
        return ["BOOT"]
    for b in reversed(OVL_BASES):
        if addr >= b:
            return [m.name for m in us_mods.values() if m.base == b]
    return []


# ---------------------------------------------------------------- driver


def port_release(serial, write=True, coverage=False):
    us_meta = tomllib.load(open(US_META, "rb"))
    names = tomllib.load(open(NAMES, "rb"))
    root = os.path.join(EXTRACTED, serial)
    if not os.path.isdir(root):
        raise SystemExit(f"{root}: extract the release first (tools/extract_disc.py)")
    rel_exe = exe_name(root)
    if serial_of(rel_exe) != serial:
        raise SystemExit(f"{root}: SYSTEM.CNF boots {rel_exe}, not {serial}")
    us_mods = load_modules(EXTRACTED, us_meta, "SLUS_010.40")
    rel_mods = load_modules(root, us_meta, rel_exe)
    unported = []
    ported = collections.Counter()

    def code(name, addr, module=None, windows=MID_WINDOWS):
        for m in module_for(addr, us_mods, module):
            if m in us_mods and m in rel_mods:
                a, why = port_code(us_mods[m], rel_mods[m], addr, windows)
                if a is not None:
                    return m, a, why
                last = why
            else:
                last = f"no {m} on this disc"
        unported.append((name, f"0x{addr:08X}", locals().get("last", "no module")))
        return None, None, None

    out = {"hle": [], "hooks": [], "idle": [], "pump": [], "patches": [], "addr": {}}
    for h in us_meta["hle_functions"]:
        if not h.get("hle"):
            continue
        m, a, why = code(h["name"], int(h["address"], 16), "BOOT", FUNC_WINDOWS)
        if a is not None:
            out["hle"].append((h, a, why))
    portable = set(names.get("hooks", {}).get("portable", []))
    # [manual.<serial>]: addresses checked by hand where the signature match
    # fails although the code is the same (register allocation differences).
    manual = names.get("manual", {}).get(serial, {})
    for h in us_meta.get("entry_hooks", []):
        if h["name"] not in portable:
            unported.append((h["name"], h["address"], "USA-only hook"))
            continue
        if h["name"] in manual:
            out["hooks"].append((h, manual[h["name"]], "manual"))
            continue
        m, a, why = code(h["name"], int(h["address"], 16), h.get("module", "BOOT"),
                         FUNC_WINDOWS)
        if a is not None:
            out["hooks"].append((h, a, why))
    for key, dst in (("idle_loops", "idle"), ("pump_only", "pump")):
        for x in us_meta.get(key, []):
            ad = int(x["address"], 16)
            m, a, why = code(f"{key}@0x{ad:08X}", ad)
            if a is not None:
                out[dst].append((m, a, why))
    for p in us_meta.get("patches", []):
        ad = int(p["address"], 16)
        key = f"patch {p.get('flag', p['set'])}@0x{ad:08X}"
        if key in manual and p.get("module") in rel_mods:
            m, a, why = p["module"], manual[key], "manual"
        else:
            m, a, why = code(key, ad, p.get("module"))
        if a is None:
            continue
        if rel_mods[m].word(a) != int(p["expected"], 16):
            unported.append((f"patch {p.get('flag', p['set'])}", p["address"],
                             f"word at 0x{a:08X} isn't {p['expected']}"))
            continue
        out["patches"].append((p, a, why))
    # A flag's patches work together (e.g. skiplogos: the fade word and the
    # loop step): when one of them doesn't port, none of them is applied.
    broken = {p.get("flag") for p in us_meta.get("patches", []) if p.get("flag")
              and any(n == f"patch {p['flag']}" or n.startswith(f"patch {p['flag']}@")
                      for n, _, _ in unported)}
    for p, a, why in [x for x in out["patches"] if x[0].get("flag") in broken]:
        out["patches"].remove((p, a, why))
        unported.append((f"patch {p['flag']}@{p['address']}", p["address"],
                         "another patch of this flag didn't port"))
    # [[pal60]]: PAL-only constants (addresses are the PAL release's own),
    # switched at run time by the "pal60" flag.
    if RELEASES.get(serial, ("", "", ""))[2] == "pal":
        for p in names.get("pal60", []):
            m, a = p["module"], p["address"]
            if m not in rel_mods:
                unported.append(("patch pal60", f"0x{a:08X}", f"no {m} on this disc"))
            elif rel_mods[m].word(a) != p["expected"]:
                unported.append(("patch pal60", f"0x{a:08X}",
                                 f"word isn't 0x{p['expected']:08X}"))
            else:
                out["patches"].append(({"set": "flag:pal60", "module": m,
                                        "address": f"0x{a:08X}", "flag": "pal60",
                                        "expected": f"0x{p['expected']:08X}",
                                        "replacement": f"0x{p['replacement']:08X}"},
                                       a, "PAL build constant"))
    for name, spec in names.get("addresses", {}).items():
        kind, mod, us_addr = spec["kind"], spec["module"], spec["us"]
        if mod not in us_mods or mod not in rel_mods:
            unported.append((name, f"0x{us_addr:08X}", f"no {mod}"))
            continue
        if kind == "data":
            a, why = port_data(us_mods[mod], rel_mods[mod], us_addr)
            # data referenced from elsewhere: try every module that has refs
            if a is None:
                for m2 in us_mods:
                    if m2 != mod and m2 in rel_mods:
                        a2, why2 = port_data(us_mods[m2], rel_mods[m2], us_addr)
                        if a2 is not None:
                            a, why = a2, f"{why2} in {m2}"
                            break
            if a is None:
                unported.append((name, f"0x{us_addr:08X}", why))
                continue
            out["addr"][name] = (a, why)
        else:
            m, a, why = code(name, us_addr, mod)
            if a is None:
                continue
            out["addr"][name] = (a, why)
            if kind == "word":
                out["addr"][name + ".value"] = (rel_mods[m].word(a), "word")

    # [groups.<feature>]: bulk USA addresses, ported as "<MODULE>:0x<usa>"
    # (ps1::release::at). `code` (any instruction), `func` (a function entry, matched
    # from its first words) and `data` map a module to a list of addresses.
    for feature, g in names.get("groups", {}).items():
        for kind in ("code", "func", "data"):
            for mod, addrs in g.get(kind, {}).items():
                for us_addr in addrs:
                    key = f"{mod}:0x{us_addr:08X}"
                    if key in manual:
                        out["addr"][key] = (manual[key], f"{feature}, manual")
                        continue
                    if mod not in us_mods or mod not in rel_mods:
                        unported.append((key, f"0x{us_addr:08X}", f"{feature}: no {mod}"))
                        continue
                    if kind == "data":
                        a, why = port_data(us_mods[mod], rel_mods[mod], us_addr)
                        if a is None:
                            for m2 in us_mods:
                                if m2 != mod and m2 in rel_mods:
                                    a2, why2 = port_data(us_mods[m2], rel_mods[m2], us_addr)
                                    if a2 is not None:
                                        a, why = a2, f"{why2} in {m2}"
                                        break
                    elif kind == "func":  # a function entry: its first words must match
                        a, why = port_code(us_mods[mod], rel_mods[mod], us_addr, FUNC_WINDOWS)
                    else:
                        a, why = port_code(us_mods[mod], rel_mods[mod], us_addr)
                    if a is None:
                        unported.append((key, f"0x{us_addr:08X}", f"{feature}: {why}"))
                        continue
                    out["addr"][key] = (a, f"{feature}, {why}")

    ported.update({k: len(v) for k, v in out.items()})
    rid, rname, video, lang = RELEASES.get(serial, ("?", serial, "?", "?"))
    print(f"{serial} ({rname}): exe {rel_exe}")
    for k in ("hle", "hooks", "idle", "pump", "patches", "addr"):
        print(f"  {k:8} {ported[k]}")
    print(f"  unported {len(unported)}")
    for n, a, why in unported:
        if why != "USA-only hook":
            print(f"    {n} {a}: {why}")
    stats = {}
    if coverage:
        stats = function_coverage(us_meta, us_mods, rel_mods)
        for m, (ok, same, tot) in stats.items():
            print(f"  functions {m:9} {ok}/{tot} matched ({same} at the USA address)")
    if not write:
        return
    path = os.path.join(REPO, "generated", f"{serial}.toml")
    with open(path, "w", newline="\n") as f:
        f.write(f"# {rname} ({serial}): USA metadata ported by tools/port_release.py.\n"
                "# Addresses and names only (no game data). Regenerate, don't edit.\n"
                "# The runtime uses this file as the interpreter's metadata on this release\n"
                "# and as its address table (ps1::release). Anything not here is off.\n\n")
        f.write(f'[release]\nserial = "{serial}"\nid = "{rid}"\nname = "{rname}"\n'
                f'exe = "{rel_exe}"\nvideo = "{video}"\nlanguage = "{lang}"\n'
                f'ported_from = "SLUS-01040"\n\n')
        f.write("[addresses]\n")
        for name, (a, why) in sorted(out["addr"].items()):
            f.write(f'"{name}" = "0x{a:08X}"  # {why}\n')
        f.write("\n[overlay_dispatch]\nverify_resident = true\n")
        for h, a, why in out["hle"]:
            f.write(f'\n[[hle_functions]]\nname = "{h["name"]}"\nlibrary = "{h["library"]}"\n'
                    f'hle = true\naddress = "0x{a:08X}"  # USA {h["address"]}, {why}\n')
        for h, a, why in out["hooks"]:
            mod = f'module = "{h["module"]}"\n' if "module" in h else ""
            f.write(f'\n[[entry_hooks]]\nname = "{h["name"]}"\naddress = "0x{a:08X}"  '
                    f'# USA {h["address"]}, {why}\n{mod}')
        for m, a, why in out["idle"]:
            f.write(f'\n[[idle_loops]]\naddress = "0x{a:08X}"  # {m}, {why}\n')
        for m, a, why in out["pump"]:
            f.write(f'\n[[pump_only]]\naddress = "0x{a:08X}"  # {m}, {why}\n')
        for p, a, why in out["patches"]:
            flag = f'flag = "{p["flag"]}"\n' if "flag" in p else ""
            src = why if p["set"] == "flag:pal60" else f'USA {p["address"]}, {why}'
            f.write(f'\n[[patches]]\nset = "{p["set"]}"\nmodule = "{p["module"]}"\n'
                    f'address = "0x{a:08X}"  # {src}\n'
                    f'expected = "{p["expected"]}"\nreplacement = "{p["replacement"]}"\n{flag}')
        for o in us_meta["overlays"]:
            if o["name"] in rel_mods:
                rel = o["binary_path"].split("extracted/", 1)[1]
                f.write(f'\n[[overlays]]\nname = "{o["name"]}"\nram_base = 0x{rel_mods[o["name"]].base:08X}\n'
                        f'binary_path = "../extracted/{serial}/{rel}"\n')
        f.write("\n# Left out: the feature using each stays off on this release.\n[unported]\n")
        # One key per name: a hook registered at several addresses (or several
        # pal60 words) would otherwise repeat a key, and a TOML table with a
        # repeated key fails to parse, so the runtime loses the whole release.
        merged = {}
        for n, a, why in unported:
            merged.setdefault(n, []).append(f"{a}: {why}")
        for n, whys in merged.items():
            f.write(f'"{n}" = "{"; ".join(whys)}"\n')
    print(f"  wrote {os.path.relpath(path, REPO)}")


def function_coverage(us_meta, us_mods, rel_mods):
    """How many USA function starts match uniquely, per module (a census)."""
    starts = collections.defaultdict(list)
    if "functions" not in us_meta:
        raise SystemExit("--coverage needs the analyzer's [[functions]] table, which "
                         "tools/gen_metadata.py no longer writes (recompiler archived at tag "
                         "archive/recompiler-2026-12-08)")
    for fn in us_meta["functions"]:
        starts["BOOT"].append(int(fn["address"], 16))
    for o in us_meta["overlays"]:
        if o["name"] in ("TITLE", "BATTLE", "MENU7", "MAINMENU", "ENDING", "INITBTL"):
            starts[o["name"]] = list(o.get("functions", []))
    res = {}
    for m, addrs in starts.items():
        if m not in rel_mods:
            continue
        ok = same = 0
        for a in addrs:
            r, _ = port_code(us_mods[m], rel_mods[m], a, FUNC_WINDOWS)
            ok += r is not None
            same += r == a
        res[m] = (ok, same, len(addrs))
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("serial", nargs="?", help="e.g. SLES-02754 (extracted/<serial>/)")
    ap.add_argument("--all", action="store_true", help="every extracted/<serial>/ release")
    ap.add_argument("--coverage", action="store_true", help="also count matched functions")
    ap.add_argument("--dry-run", action="store_true", help="report only")
    a = ap.parse_args()
    serials = ([s for s in sorted(os.listdir(EXTRACTED)) if s in RELEASES and s != "SLUS-01040"]
               if a.all else [a.serial])
    if not serials or serials == [None]:
        ap.error("give a serial or --all")
    for s in serials:
        port_release(s, write=not a.dry_run, coverage=a.coverage)


if __name__ == "__main__":
    sys.exit(main())
