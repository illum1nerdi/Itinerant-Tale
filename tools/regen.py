#!/usr/bin/env python3
"""Regenerate recompiled code from the disc and (re)configure the build.

    python tools/regen.py            # extract (if needed), analyze, recompile, configure
    python tools/regen.py --build    # ... and build ItinerantTale.exe

Steps:
  1. tools/extract_disc.py -> extracted/   (only if missing)
  2. ps1Analyzer  disc.bin  -> generated/vagrant_story_recomp.toml
  3. ps1Recomp    toml      -> generated/recompiled_out.cpp
  4. cmake configure build/game (picks up generated/recompiled_out.cpp)

The framework tools are built into build/tools on first use.  Extra analyzer
entry points (functions the prologue scan misses) live in
configs/extra_functions.txt, one hex address per line, '#' comments allowed.
"""
import argparse
import os
import subprocess
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(REPO, "ISO", "Vagrant Story (USA).bin")
GEN = os.path.join(REPO, "generated")
TOOLS = os.path.join(REPO, "build", "tools")
ANALYZER = os.path.join(TOOLS, "ps1Analyzer", "ps1Analyzer.exe")
RECOMP = os.path.join(TOOLS, "ps1Recomp", "ps1Recomp.exe")
EXTRA = os.path.join(REPO, "configs", "extra_functions.txt")
HLE_OFF = os.path.join(REPO, "configs", "hle_disable.txt")
HLE_ON = os.path.join(REPO, "configs", "hle_enable.txt")
ENTRY_HOOKS = os.path.join(REPO, "configs", "entry_hooks.txt")
PATCHES = os.path.join(REPO, "configs", "patches.txt")
LOCAL_JUMPS = os.path.join(REPO, "configs", "local_jumps.txt")
IDLE = os.path.join(REPO, "configs", "idle_loops.txt")
PUMP_ONLY = os.path.join(REPO, "configs", "pump_only.txt")
JOBS = str(os.cpu_count() or 8)


def run(cmd, log=None, **kw):
    print("+", " ".join(f'"{c}"' if " " in c else c for c in cmd))
    if log:
        with open(log, "w", encoding="utf-8", errors="replace") as f:
            r = subprocess.run(cmd, cwd=REPO, stdout=f, stderr=subprocess.STDOUT, **kw)
    else:
        r = subprocess.run(cmd, cwd=REPO, **kw)
    if r.returncode != 0:
        sys.exit(f"failed ({r.returncode}): {cmd[0]}" + (f" -- see {log}" if log else ""))


def extra_funcs():
    """--add-func for configs/extra_functions.txt."""
    out = []
    for path in (EXTRA,):
        if not os.path.exists(path):
            continue
        for line in open(path, encoding="utf-8"):
            line = line.split("#")[0].strip()
            if line:
                out += ["--add-func", line]
    return out


def apply_hle_disable(toml_path):
    """Turn off [[hle_functions]] entries listed in configs/hle_disable.txt.

    The PsyQ matcher can pick the wrong one of two identical-code functions,
    and some HLE replacements don't fit a game that runs its own libetc. A
    disabled entry is recompiled from the game's code instead.
    """
    if not os.path.exists(HLE_OFF):
        return
    want = set()
    for line in open(HLE_OFF, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if line:
            want.add(int(line, 16))
    text = open(toml_path, encoding="utf-8").read()
    blocks = text.split("[[hle_functions]]")
    hit = set()
    for i in range(1, len(blocks)):
        m = re.search(r'address = "(0x[0-9A-Fa-f]+)"', blocks[i])
        if m and int(m.group(1), 16) in want:
            blocks[i] = blocks[i].replace("hle = true", "hle = false", 1)
            hit.add(int(m.group(1), 16))
    text = "[[hle_functions]]".join(blocks)

    # The analyzer leaves PsyQ-matched addresses out of [[functions]], and the
    # recompiler emits an empty stub for a jal target it has no function for.
    # Add each disabled entry as a function, sized up to the next known start.
    listed = {int(a, 16) for a in re.findall(
        r'\[\[functions\]\][^\[]*?address = "(0x[0-9A-Fa-f]+)"', text)}
    starts = sorted(listed | {int(a, 16) for a in re.findall(
        r'address = "(0x[0-9A-Fa-f]+)"', text)})
    added = []
    for addr in sorted(hit - listed):
        nxt = next((s for s in starts if s > addr), None)
        if nxt is None:
            print(f"warning: hle_disable 0x{addr:08X}: no following function to size it by")
            continue
        added.append(f'[[functions]]\nleaf = false\nsize = {nxt - addr}\n'
                     f'source = "hle_disable"\naddress = "0x{addr:08X}"\n'
                     f'name = "func_{addr:08X}"\n\n')
    if added:
        text += "\n# From configs/hle_disable.txt (tools/regen.py)\n" + "".join(added)
    with open(toml_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    for addr in sorted(want - hit):
        print(f"warning: hle_disable 0x{addr:08X}: the analyzer found no PsyQ match there")
    print(f"hle_disable: {len(hit)} HLE entries turned off")


def registered_hle_names():
    """Names passed to psyq_register(...) in the runtime sources."""
    names = set()
    src = os.path.join(REPO, "ps1recomp", "ps1Runtime", "src", "psyq")
    for fn in os.listdir(src) if os.path.isdir(src) else []:
        if fn.endswith(".cpp"):
            text = open(os.path.join(src, fn), encoding="utf-8", errors="replace").read()
            names.update(re.findall(r'psyq_register\(\s*"([^"]+)"', text))
    return names


def append_hle_enable(toml_path):
    """Append configs/hle_enable.txt as [[hle_functions]] (hle = true).

    For library functions the PsyQ matcher missed but whose neighbours it
    replaced; [[hle_functions]] wins over a [[functions]] entry at the same
    address in the recompiler.
    """
    if not os.path.exists(HLE_ON):
        return
    n = 0
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/hle_enable.txt (tools/regen.py)\n")
        disabled = set(addr_list(HLE_OFF))
        registry = registered_hle_names()
        for line in open(HLE_ON, encoding="utf-8"):
            parts = line.split("#")[0].split()
            if not parts:
                continue
            if len(parts) != 2:
                sys.exit(f"hle_enable: malformed line (want '<address> <name>'): {line.strip()}")
            addr, name = int(parts[0], 16), parts[1]
            if addr in disabled:
                sys.exit(f"hle_enable: 0x{addr:08X} is also in hle_disable.txt")
            if registry and name not in registry:
                sys.exit(f"hle_enable: {name} is not registered in the runtime's PsyQ registry")
            lib = name.split("_")[0]
            f.write(f'[[hle_functions]]\nhle = true\nlibrary = "{lib}"\n'
                    f'name = "{name}"\naddress = "0x{addr:08X}"\n\n')
            n += 1
    print(f"hle_enable: {n}")


def append_entry_hooks(toml_path):
    """Append configs/entry_hooks.txt ('[<OVERLAY>:]<address> <hook>') as [[entry_hooks]].

    The function is still translated; the runtime hook registered under
    <hook> (psyq_register_entry_hook) runs on entry to observe arguments.
    """
    if not os.path.exists(ENTRY_HOOKS):
        return
    registered = set()
    src = os.path.join(REPO, "ps1recomp", "ps1Runtime", "src", "psyq")
    for fn in os.listdir(src) if os.path.isdir(src) else []:
        if fn.endswith(".cpp"):
            text = open(os.path.join(src, fn), encoding="utf-8", errors="replace").read()
            registered.update(re.findall(r'psyq_register_(?:entry|arg)_hook\(\s*"([^"]+)"', text))
    n = 0
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/entry_hooks.txt (tools/regen.py)\n")
        for line in open(ENTRY_HOOKS, encoding="utf-8"):
            parts = line.split("#")[0].split()
            if not parts:
                continue
            if len(parts) != 2:
                sys.exit(f"entry_hooks: malformed line (want '[<OVERLAY>:]<address> <hook>'): {line.strip()}")
            module, _, addr_s = parts[0].rpartition(":")
            addr, name = int(addr_s, 16), parts[1]
            if name not in registered:
                sys.exit(f"entry_hooks: {name} is not registered (psyq_register_entry_hook)")
            mod = f'module = "{module}"\n' if module else ""
            f.write(f'[[entry_hooks]]\nname = "{name}"\naddress = "0x{addr:08X}"\n{mod}\n')
            n += 1
    print(f"entry_hooks: {n}")


def append_patches(toml_path, sets):
    """Append configs/patches.txt entries in the enabled sets as [[patches]].

    Line format: <set> <module> <address> <expected> <replacement>  # note
    The recompiler replaces the word it translates (never the bytes that
    overlay verification compares) and fails if the original word differs
    from <expected> or the patch lands in no function. The "default" set is
    always on; others (e.g. "dev") only with --patches. A "flag:<name>" set is
    always compiled in, switched at run time by that runtime flag.
    """
    if not os.path.exists(PATCHES):
        return
    enabled = {"default"} | set(sets)
    n = 0
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/patches.txt (tools/regen.py)\n")
        for line in open(PATCHES, encoding="utf-8"):
            note = line.split("#", 1)[1].strip() if "#" in line else ""
            parts = line.split("#")[0].split()
            if not parts:
                continue
            if len(parts) != 5:
                sys.exit(f"patches: malformed line (want '<set> <module> <address> "
                         f"<expected> <replacement>'): {line.strip()}")
            pset, module, addr, expected, repl = parts
            flag = pset[5:] if pset.startswith("flag:") else ""
            if pset not in enabled and not flag:
                continue
            addr, expected, repl = (int(x, 16) for x in (addr, expected, repl))
            if addr & 3:
                sys.exit(f"patches: unaligned address 0x{addr:08X}")
            note = note.replace("\\", "/").replace('"', "'")
            f.write(f'[[patches]]\nset = "{pset}"\nmodule = "{module}"\n'
                    f'address = "0x{addr:08X}"\nexpected = "0x{expected:08X}"\n'
                    f'replacement = "0x{repl:08X}"\nnote = "{note}"\n'
                    + (f'flag = "{flag}"\n' if flag else "") + "\n")
            n += 1
    print(f"patches: {n} (sets: {', '.join(sorted(enabled))})")


def append_local_jumps(toml_path):
    """Append configs/local_jumps.txt entries as [[local_jumps]].

    Line format: <module> <entry> <body_start> <label>...  where a label is
    an address or <addr>+<stride>*<count>. The recompiler fails if an entry
    is not an overlay function or a label lies outside its body.
    """
    if not os.path.exists(LOCAL_JUMPS):
        return
    n = 0
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/local_jumps.txt (tools/regen.py)\n")
        for line in open(LOCAL_JUMPS, encoding="utf-8"):
            parts = line.split("#")[0].split()
            if not parts:
                continue
            if len(parts) < 4:
                sys.exit(f"local_jumps: malformed line: {line.strip()}")
            module, entry, start = parts[0], int(parts[1], 16), int(parts[2], 16)
            labels = []
            for tok in parts[3:]:
                if "+" in tok:
                    addr, rest = tok.split("+", 1)
                    stride, count = rest.split("*", 1)
                    a0, st, ct = int(addr, 16), int(stride, 16), int(count, 0)
                    labels += [a0 + st * k for k in range(ct)]
                else:
                    labels.append(int(tok, 16))
            f.write(f'[[local_jumps]]\nmodule = "{module}"\nentry = "0x{entry:08X}"\n'
                    f'body_start = "0x{start:08X}"\nlabels = ['
                    + ", ".join(f'"0x{x:08X}"' for x in labels) + "]\n\n")
            n += 1
    print(f"local_jumps: {n}")


def addr_list(path):
    """Hex addresses from a configs/*.txt list ('#' comments allowed)."""
    if not os.path.exists(path):
        return []
    out = []
    for line in open(path, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if line:
            out.append(int(line, 16))
    return out


def append_idle_loops(toml_path):
    """Append configs/idle_loops.txt to the toml as [[idle_loops]] tables."""
    loops = addr_list(IDLE)
    if not loops:
        return
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/idle_loops.txt (tools/regen.py)\n")
        for a in loops:
            f.write(f'[[idle_loops]]\naddress = "0x{a:08X}"\n\n')
    print(f"idle_loops: {len(loops)}")


def append_pump_only(toml_path):
    """Append configs/pump_only.txt to the toml as [[pump_only]] tables."""
    branches = addr_list(PUMP_ONLY)
    if not branches:
        return
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/pump_only.txt (tools/regen.py)\n")
        for a in branches:
            f.write(f'[[pump_only]]\naddress = "0x{a:08X}"\n\n')
    print(f"pump_only: {len(branches)}")


def append_overlays(toml_path):
    """Append [[overlays]] for configs/overlays.txt (tools/gen_overlays.py)."""
    import gen_overlays
    mods = gen_overlays.wanted_modules()
    if not mods:
        return
    text, report = gen_overlays.overlay_tables(mods)
    with open(toml_path, "a", encoding="utf-8", newline="\n") as f:
        f.write("\n# From configs/overlays.txt (tools/gen_overlays.py)\n")
        f.write(text)
        # Several overlays share each slot: dispatch must check which is resident.
        f.write("\n[overlay_dispatch]\nverify_resident = true\n")
    for r in report:
        print("overlays: " + r)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", action="store_true")
    ap.add_argument("--patches", default="",
                    help="extra patch sets from configs/patches.txt, comma-separated (e.g. dev); "
                         "don't commit generated/*.toml built with them")
    a = ap.parse_args()

    if not os.path.exists(BIN):
        sys.exit(f"disc image not found: {BIN}")
    os.makedirs(GEN, exist_ok=True)

    if not os.path.exists(os.path.join(REPO, "extracted", "SLUS_010.40")):
        run([sys.executable, "-I", "tools/extract_disc.py", BIN, "extracted"])

    if not os.path.exists(os.path.join(TOOLS, "build.ninja")):
        run(["cmake", "-S", "ps1recomp", "-B", TOOLS, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", "-DPS1RECOMP_BUILD_TESTS=OFF"])
    # Always (incremental): the tools change along with the runtime.
    run(["cmake", "--build", TOOLS, "-j", JOBS, "--target", "ps1Analyzer", "ps1Recomp"],
        log=os.path.join(GEN, "tools_build.log"))

    toml = os.path.join(GEN, "vagrant_story_recomp.toml")
    # Repo-relative paths: the analyzer records its input path in the toml,
    # which is tracked, so it must not contain machine-specific paths.
    rel = lambda p: os.path.relpath(p, REPO).replace(os.sep, "/")
    run([ANALYZER, rel(BIN), rel(toml)] + extra_funcs(),
        log=os.path.join(GEN, "analyzer.log"))
    apply_hle_disable(toml)
    append_hle_enable(toml)
    append_entry_hooks(toml)
    append_patches(toml, [x for x in a.patches.split(",") if x])
    append_local_jumps(toml)
    append_idle_loops(toml)
    append_pump_only(toml)
    append_overlays(toml)
    run([RECOMP, rel(toml), "generated/recompiled_out.cpp"],
        log=os.path.join(GEN, "recomp.log"))

    run(["cmake", "-S", ".", "-B", os.path.join("build", "game"), "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release"], stdout=subprocess.DEVNULL)
    if a.build:
        run(["cmake", "--build", os.path.join("build", "game"), "-j", JOBS,
             "--target", "ps1Runtime"])
    print("regen done")


if __name__ == "__main__":
    main()
