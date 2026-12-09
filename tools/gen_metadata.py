#!/usr/bin/env python3
"""Write the interpreter's metadata TOML: generated/vagrant_story_recomp.toml.

    python -I tools/gen_metadata.py                # write generated/vagrant_story_recomp.toml
    python -I tools/gen_metadata.py -o some.toml   # write elsewhere (e.g. to diff first)
    python -I tools/gen_metadata.py --patches dev  # also enable the "dev" patch set

No analyzer, no recompiler. The interpreter (Interpreter::loadMetadata) reads
only these tables, and this writes only these:

  [[hle_functions]]  configs/psyq_matches.toml (frozen PsyQ matches), with
                     configs/hle_disable.txt turned off and configs/hle_enable.txt added
  [[stubs]]          configs/psyq_matches.toml (PS1_DIFF differential test only)
  [[entry_hooks]]    configs/entry_hooks.txt
  [[patches]]        configs/patches.txt
  [[idle_loops]]     configs/idle_loops.txt
  [[pump_only]]      configs/pump_only.txt
  [[overlays]]       configs/overlays.txt + tools/vsmap.py (name, ram_base, size,
                     binary_path: addresses and paths only, no game bytes)

Addresses and names only: nothing here is game code or data. tools/diff_metadata.py
compares two such files table by table.
"""
import argparse
import fnmatch
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vsmap  # noqa: E402

REPO = vsmap.REPO
CFG = os.path.join(REPO, "configs")
GEN = os.path.join(REPO, "generated")
OUT = os.path.join(GEN, "vagrant_story_recomp.toml")
FROZEN = os.path.join(CFG, "psyq_matches.toml")
HLE_OFF = os.path.join(CFG, "hle_disable.txt")
HLE_ON = os.path.join(CFG, "hle_enable.txt")
ENTRY_HOOKS = os.path.join(CFG, "entry_hooks.txt")
PATCHES = os.path.join(CFG, "patches.txt")
IDLE = os.path.join(CFG, "idle_loops.txt")
PUMP_ONLY = os.path.join(CFG, "pump_only.txt")
OVERLAYS = os.path.join(CFG, "overlays.txt")
PSYQ_SRC = os.path.join(REPO, "ps1recomp", "ps1Runtime", "src", "psyq")


def lines_of(path):
    """(text-before-'#', comment) for each line of a configs/*.txt list."""
    if not os.path.exists(path):
        return
    with open(path, encoding="utf-8-sig") as f:
        for line in f:
            body, _, note = line.partition("#")
            yield body.split(), note.strip(), line.strip()


def addr_list(path):
    return [int(p[0], 16) for p, _, _ in lines_of(path) if p]


def registered(pattern):
    """Names passed to psyq_register*(...) in the runtime sources."""
    names = set()
    if os.path.isdir(PSYQ_SRC):
        for fn in os.listdir(PSYQ_SRC):
            if fn.endswith(".cpp"):
                with open(os.path.join(PSYQ_SRC, fn), encoding="utf-8", errors="replace") as f:
                    names.update(re.findall(pattern, f.read()))
    return names


def frozen_blocks():
    """The frozen [[hle_functions]] and [[stubs]] blocks, as text, in file order."""
    with open(FROZEN, encoding="utf-8") as f:
        text = f.read()
    blocks = [b.strip() for b in re.split(r"\n(?=\[\[)", text) if b.startswith("[[")]
    hle = [b for b in blocks if b.startswith("[[hle_functions]]")]
    stubs = [b for b in blocks if b.startswith("[[stubs]]")]
    if len(hle) + len(stubs) != len(blocks):
        sys.exit(f"{FROZEN}: only [[hle_functions]] and [[stubs]] belong here")
    return hle, stubs


def hle_tables():
    hle, stubs = frozen_blocks()
    want = set(addr_list(HLE_OFF))
    hit, out = set(), []
    for b in hle:
        m = re.search(r'address = "(0x[0-9A-Fa-f]+)"', b)
        if m and int(m.group(1), 16) in want:
            b = b.replace("hle = true", "hle = false", 1)
            hit.add(int(m.group(1), 16))
        out.append(b)
    for a in sorted(want - hit):
        print(f"warning: hle_disable 0x{a:08X}: no frozen PsyQ match there")
    n_off = len(hit)

    enable = []
    disabled = set(want)
    reg = registered(r'psyq_register\(\s*"([^"]+)"')
    for parts, _, raw in lines_of(HLE_ON):
        if not parts:
            continue
        if len(parts) != 2:
            sys.exit(f"hle_enable: malformed line (want '<address> <name>'): {raw}")
        addr, name = int(parts[0], 16), parts[1]
        if addr in disabled:
            sys.exit(f"hle_enable: 0x{addr:08X} is also in hle_disable.txt")
        if reg and name not in reg:
            sys.exit(f"hle_enable: {name} is not registered in the runtime's PsyQ registry")
        lib = name.split("_")[0]
        enable.append(f'[[hle_functions]]\nhle = true\nlibrary = "{lib}"\n'
                      f'name = "{name}"\naddress = "0x{addr:08X}"')
    return out, enable, stubs, n_off


def entry_hooks():
    reg = registered(r'psyq_register_(?:entry|arg)_hook\(\s*"([^"]+)"')
    out = []
    for parts, _, raw in lines_of(ENTRY_HOOKS):
        if not parts:
            continue
        if len(parts) != 2:
            sys.exit(f"entry_hooks: malformed line (want '[<OVERLAY>:]<address> <hook>'): {raw}")
        module, _, addr_s = parts[0].rpartition(":")
        addr, name = int(addr_s, 16), parts[1]
        if name not in reg:
            sys.exit(f"entry_hooks: {name} is not registered (psyq_register_entry_hook)")
        mod = f'\nmodule = "{module}"' if module else ""
        out.append(f'[[entry_hooks]]\nname = "{name}"\naddress = "0x{addr:08X}"{mod}')
    return out


def patches(sets):
    """Line format: <set> <module> <address> <expected> <replacement>  # note.
    "default" is always on; others only with --patches; "flag:<name>" is
    always written and switched at run time by that runtime flag."""
    enabled = {"default"} | set(sets)
    out = []
    for parts, note, raw in lines_of(PATCHES):
        if not parts:
            continue
        if len(parts) != 5:
            sys.exit(f"patches: malformed line (want '<set> <module> <address> "
                     f"<expected> <replacement>'): {raw}")
        pset, module, addr, expected, repl = parts
        flag = pset[5:] if pset.startswith("flag:") else ""
        if pset not in enabled and not flag:
            continue
        addr, expected, repl = (int(x, 16) for x in (addr, expected, repl))
        if addr & 3:
            sys.exit(f"patches: unaligned address 0x{addr:08X}")
        note = note.replace("\\", "/").replace('"', "'")
        out.append(f'[[patches]]\nset = "{pset}"\nmodule = "{module}"\n'
                   f'address = "0x{addr:08X}"\nexpected = "0x{expected:08X}"\n'
                   f'replacement = "0x{repl:08X}"\nnote = "{note}"'
                   + (f'\nflag = "{flag}"' if flag else ""))
    return out, enabled


def wanted_modules():
    """configs/overlays.txt names (tools/vsmap.py modules); a glob takes every match."""
    out = []
    for parts, _, _ in lines_of(OVERLAYS):
        if not parts:
            continue
        line = parts[0].upper()
        names = (sorted(m for m in vsmap.OVERLAYS if fnmatch.fnmatchcase(m, line))
                 if any(c in line for c in "*?[") else [line])
        out += [m for m in names if m not in out]
    return out


def overlay_tables(out_dir):
    """[[overlays]] for configs/overlays.txt. Modules whose file is byte-identical
    to an earlier one at the same base are dropped (many PLG numbers are
    copies); the interpreter looks a hook's module up by name."""
    images = {}
    for name in wanted_modules():
        try:
            images[name] = vsmap.load_module(name)
        except FileNotFoundError:
            print(f"overlays: {name}: not extracted, skipped")
    seen, out, aliases = {}, [], {}
    for mod, (data, base) in images.items():
        key = (base, hashlib.sha1(data).digest())
        if key in seen:
            aliases[seen[key]].append(mod)
            continue
        seen[key] = mod
        aliases[mod] = []
        path, _ = vsmap.OVERLAYS[mod]
        rel = os.path.relpath(os.path.join(vsmap.EXTRACTED, path), out_dir).replace("\\", "/")
        out.append((mod, f'[[overlays]]\nname = "{mod}"\nram_base = 0x{base:08X}\n'
                         f'size = {len(data)}\nbinary_path = "{rel}"'))
    texts = []
    for mod, t in out:
        same = aliases[mod]
        texts.append((f"# Also serves {', '.join(same)} (byte-identical files)\n" if same else "") + t)
    return texts


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-o", "--out", default=OUT)
    ap.add_argument("--patches", default="",
                    help="extra patch sets from configs/patches.txt, comma-separated (e.g. dev); "
                         "don't commit generated/*.toml built with them")
    a = ap.parse_args()

    out_dir = os.path.dirname(os.path.abspath(a.out))
    hle, enable, stubs, n_off = hle_tables()
    hooks = entry_hooks()
    pt, enabled = patches([x for x in a.patches.split(",") if x])
    idle, pump = addr_list(IDLE), addr_list(PUMP_ONLY)
    ovl = overlay_tables(out_dir)

    def sec(title, blocks):
        return (f"# {title}\n" + "\n\n".join(blocks) + "\n") if blocks else ""

    parts = [
        "# Interpreter metadata (generated by tools/gen_metadata.py; do not edit).\n"
        "# Addresses, sizes, names and paths only. Sources: configs/*.txt,\n"
        "# configs/psyq_matches.toml, tools/vsmap.py.\n",
        sec("PsyQ library matches (configs/psyq_matches.toml, configs/hle_disable.txt)", hle),
        sec("configs/hle_enable.txt", enable),
        sec("configs/entry_hooks.txt", hooks),
        sec("configs/patches.txt", pt),
        sec("configs/idle_loops.txt", [f'[[idle_loops]]\naddress = "0x{x:08X}"' for x in idle]),
        sec("configs/pump_only.txt", [f'[[pump_only]]\naddress = "0x{x:08X}"' for x in pump]),
        sec("PS1_DIFF differential test only (configs/psyq_matches.toml)", stubs),
        sec("configs/overlays.txt (tools/vsmap.py)", ovl),
    ]
    os.makedirs(out_dir, exist_ok=True)
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(p for p in parts if p))
    print(f"hle_functions: {len(hle) + len(enable)} ({n_off} turned off, {len(enable)} enabled)")
    print(f"entry_hooks: {len(hooks)}, patches: {len(pt)} (sets: {', '.join(sorted(enabled))}), "
          f"idle_loops: {len(idle)}, pump_only: {len(pump)}, stubs: {len(stubs)}, "
          f"overlays: {len(ovl)}")
    print(f"wrote {os.path.relpath(a.out, REPO)}")


if __name__ == "__main__":
    main()
