"""Import function names from rood-reverse (CC0) into tools/symbols/.

    python -I tools/import_symbols.py                       # uses external/rood-reverse
    python -I tools/import_symbols.py --rr PATH -v          # other clone, per-file report

rood-reverse is a CC0 Vagrant Story decompilation. Only names and addresses
are taken from it (see docs/references.md): never its C or asm.

Names come from two places:
  1. config/<module>/symbol_addrs.txt: `name = 0xADDR;` (addresses given).
  2. Function definitions and INCLUDE_ASM(...) entries in its C sources. These
     carry no address, so each source file is aligned against the function
     starts in OUR disc's module bytes. Anchors are names whose address is
     known (func_XXXXXXXX, symbol_addrs entries, the file's start offset from
     splat.yaml). Between two anchors, the unknown names are assigned only if
     the number of function starts we detect in that gap equals the number of
     names the source lists there. Anything ambiguous is skipped, not guessed.

Output: tools/symbols/<MODULE>.txt, one `0xADDR name source` line per symbol,
with MODULE as named in tools/vsmap.py (BOOT, BATTLE, MENU0, PLG005, ...).
Sources: rr:symbol_addrs, rr:source (aligned C name), rr:asm (func_XXXXXXXX
from INCLUDE_ASM), heuristic (a start we detected that has no name).
"""
import argparse
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vsmap  # noqa: E402

OUT_DIR = os.path.join(vsmap.REPO, "tools", "symbols")
JR_RA = 0x03E00008

SUBSEG_LIST = re.compile(r"^\s*-\s*\[\s*(0x[0-9A-Fa-f]+|\d+)\s*,\s*([\w.]+)\s*(?:,\s*([^\],]+?))?\s*(?:,[^\]]*)?\]")
SUBSEG_DICT = re.compile(r"^\s*-\s*\{\s*start:\s*(0x[0-9A-Fa-f]+|\d+)\s*,\s*type:\s*([\w.]+)(?:\s*,\s*name:\s*([^,}]+))?")
SYMBOL_LINE = re.compile(r"^\s*([A-Za-z_]\w*)\s*=\s*(0x[0-9A-Fa-f]+)\s*;")
AUTO_NAME = re.compile(r"^func_([0-9A-Fa-f]{8})$")
INCLUDE_ASM = re.compile(r"INCLUDE_ASM\s*\(\s*\"[^\"]*\"\s*,\s*(\w+)\s*\)")
C_KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "do", "else"}


def module_name(basename):
    """rood-reverse basename (e.g. 'MENU/MENU0.PRG') -> tools/vsmap.py name."""
    if basename.upper() == vsmap.BOOT_EXE:
        return "BOOT"
    return os.path.splitext(os.path.basename(basename))[0].upper()


def parse_splat(path):
    """Minimal splat.yaml reader: options we need and the code segment's subsegments."""
    opts, segs = {}, []
    seg_start = seg_vram = None
    for line in open(path, encoding="utf-8"):
        line = line.split("#", 1)[0].rstrip()
        m = re.match(r"^\s{2}(basename|src_path):\s*(\S+)", line)
        if m:
            opts[m.group(1)] = m.group(2)
            continue
        m = re.match(r"^\s*-?\s*start:\s*(0x[0-9A-Fa-f]+)\s*$", line)
        if m:
            seg_start = int(m.group(1), 16)
            continue
        m = re.match(r"^\s*vram:\s*(0x[0-9A-Fa-f]+)", line)
        if m:
            seg_vram = int(m.group(1), 16)
            continue
        m = SUBSEG_LIST.match(line) or SUBSEG_DICT.match(line)
        if m and seg_vram is not None:
            # splat offsets: hex with 0x, decimal without ([0, c] opens PLG047)
            off = int(m.group(1), 16 if m.group(1).lower().startswith("0x") else 10)
            name = (m.group(3) or "").strip().strip("'\"")
            segs.append((seg_vram + off - seg_start, m.group(2), name or f"{off:X}"))
    return opts, segs


def _blank(m):
    """Same-length blank-out, keeping newlines, so offsets stay valid."""
    return re.sub(r"[^\n]", " ", m.group(0))


def c_functions(path):
    """Function names in source order: definitions and INCLUDE_ASM entries."""
    text = open(path, encoding="utf-8", errors="replace").read()
    text = re.sub(r"/\*.*?\*/", _blank, text, flags=re.S)
    text = re.sub(r"//[^\n]*", _blank, text)
    asm = {m.start(): m.group(1) for m in INCLUDE_ASM.finditer(text)}
    text = re.sub(r"\"(\\.|[^\"\\\n])*\"", _blank, text)
    text = re.sub(r"'(\\.|[^'\\\n])*'", _blank, text)
    text = re.sub(r"(?m)^[ \t]*#.*$", _blank, text)
    names, depth, i, n = [], 0, 0, len(text)
    while i < n:
        c = text[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
        elif depth == 0 and i in asm:
            names.append(asm[i])
        elif depth == 0 and c == "(":
            m = re.search(r"(\w+)\s*$", text[max(0, i - 200):i])
            close = _match_paren(text, i)
            if m and close and m.group(1) not in C_KEYWORDS and m.group(1) != "INCLUDE_ASM":
                after = text[close + 1:close + 200].lstrip()
                if after.startswith("{"):
                    stmt = max(text.rfind(";", 0, i), text.rfind("}", 0, i))
                    if "inline" not in text[stmt + 1:i]:
                        names.append(m.group(1))
                    i = close
        i += 1
    seen, ordered = set(), []
    for nm in names:  # NON_MATCHING blocks list a function twice
        if nm not in seen:
            seen.add(nm)
            ordered.append(nm)
    return ordered


def _match_paren(text, i):
    depth = 0
    for j in range(i, min(len(text), i + 4000)):
        if text[j] == "(":
            depth += 1
        elif text[j] == ")":
            depth -= 1
            if depth == 0:
                return j
    return None


def function_starts(data, base, code_ranges):
    """Function starts we can see in the module bytes on our own disc.

    A start is a jal target inside the module, or the first instruction after
    a `jr ra` + delay slot (skipping zero padding) that no local branch jumps
    across. Code after a mid-function `jr ra` is only reachable through a
    branch from the same function, so such a branch always crosses it.
    Only branches whose source and target lie in the same compiled C file
    count: data words decoded as branches would otherwise mark wide ranges.
    Remaining errors change the per-gap count and get the gap skipped by
    align_file.
    """
    n = len(data) // 4
    words = struct.unpack_from(f"<{n}I", data)
    end = base + n * 4
    starts = set()
    cover = [0] * (n + 1)  # cover[k] > 0: some branch crosses the boundary before word k
    file_of = [-1] * (n + 1)
    for fid, (lo_a, hi_a) in enumerate(code_ranges):
        for k in range(max(0, (lo_a - base) // 4), min(n, (hi_a - base) // 4)):
            file_of[k] = fid
    for i, w in enumerate(words):
        op = w >> 26
        if op == 3:
            pc = base + i * 4
            tgt = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
            if base <= tgt < end:
                starts.add(tgt)
            continue
        if op == 2:
            t = ((((base + i * 4 + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)) - base) // 4
        elif 4 <= op <= 7 or (op == 1 and (w >> 16 & 0x1F) in (0, 1)) or \
                (op in (0x10, 0x12) and (w >> 21 & 0x1F) == 8):
            t = i + 1 + (((w & 0xFFFF) ^ 0x8000) - 0x8000)
        else:
            continue
        if 0 <= t < n and t != i and file_of[i] >= 0 and file_of[i] == file_of[t]:
            lo, hi = min(i, t), max(i, t)
            cover[lo + 1] += 1
            cover[hi + 1] -= 1
    crossed, run = [False] * (n + 1), 0
    for k in range(n + 1):
        run += cover[k]
        crossed[k] = run > 0
    for i, w in enumerate(words):
        if w == JR_RA:
            j = i + 2
            while j < n and words[j] == 0:
                j += 1
            if j < n and not crossed[j]:
                starts.add(base + j * 4)
    return starts


def align_file(names, start, end, known, starts):
    """Assign addresses to names in [start, end). Returns ({name: addr}, report)."""
    items = [known.get(nm) for nm in names]
    if items and items[0] is None:
        items[0] = start
    anchors = [(k, a) for k, a in enumerate(items) if a is not None]
    if [a for _, a in anchors] != sorted(a for _, a in anchors) or \
            any(not (start <= a < end) for _, a in anchors):
        return {}, "anchors out of order or outside file range"
    out = {names[k]: a for k, a in anchors}
    skipped = 0
    bounds = anchors + [(len(items), end)]
    for (k0, a0), (k1, a1) in zip(bounds, bounds[1:]):
        want = k1 - k0 - 1
        if want == 0:
            continue
        cands = sorted(s for s in starts if a0 < s < a1)
        if len(cands) == want:
            for k, s in zip(range(k0 + 1, k1), cands):
                out[names[k]] = s
        else:
            skipped += want
    return out, f"{len(out)}/{len(names)} placed, {skipped} skipped"


def import_module(rr, cfg_dir, verbose):
    opts, segs = parse_splat(os.path.join(cfg_dir, "splat.yaml"))
    mod = module_name(opts["basename"])
    try:
        data, base = vsmap.load_module(mod)
    except (KeyError, FileNotFoundError) as e:
        print(f"  skip {opts['basename']}: not in vsmap/extracted ({e})")
        return mod, {}
    syms = {}  # addr -> (name, source)
    known = {}
    sym_path = os.path.join(cfg_dir, "symbol_addrs.txt")
    if os.path.exists(sym_path):
        for line in open(sym_path, encoding="utf-8"):
            m = SYMBOL_LINE.match(line)
            if m:
                a = int(m.group(2), 16)
                known[m.group(1)] = a
                syms.setdefault(a, (m.group(1), "rr:symbol_addrs"))
    code_end = base + len(data)
    c_ranges = [(a, segs[k + 1][0] if k + 1 < len(segs) else code_end)
                for k, (a, t, _) in enumerate(segs) if t == "c"]
    starts = function_starts(data, base, c_ranges)
    placed = missed = 0
    for idx, (addr, typ, name) in enumerate(segs):
        if typ != "c":
            continue
        nxt = segs[idx + 1][0] if idx + 1 < len(segs) else code_end
        src = os.path.join(rr, opts["src_path"], name + ".c")
        if not os.path.exists(src):
            continue
        names = c_functions(src)
        local = dict(known)
        for nm in names:
            m = AUTO_NAME.match(nm)
            if m:
                local[nm] = int(m.group(1), 16)
        got, report = align_file(names, addr, nxt, local, starts | set(local.values()))
        for nm, a in got.items():
            if not AUTO_NAME.match(nm):
                syms.setdefault(a, (nm, "rr:source"))
            else:
                syms.setdefault(a, (nm, "rr:asm"))
        named = [nm for nm in names if not AUTO_NAME.match(nm)]
        placed += sum(1 for nm in named if nm in got)
        missed += sum(1 for nm in named if nm not in got)
        if verbose:
            print(f"    {name}.c @0x{addr:08X}: {report}")
    # Unnamed function starts we detected inside compiled C files: they keep
    # "containing function" lookups (disasm --xrefs) from overshooting.
    for a in starts:
        if any(lo <= a < hi for lo, hi in c_ranges):
            syms.setdefault(a, (f"func_{a:08X}", "heuristic"))
    print(f"  {mod:9} {len(syms):5} symbols ({placed} source names placed, {missed} skipped)")
    return mod, syms


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rr", default=os.path.join(vsmap.REPO, "external", "rood-reverse"),
                    help="path to a rood-reverse clone")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()
    cfg_root = os.path.join(a.rr, "config")
    if not os.path.isdir(cfg_root):
        sys.exit(f"no rood-reverse config at {cfg_root}")
    os.makedirs(OUT_DIR, exist_ok=True)
    total = 0
    for dirpath, _, files in sorted(os.walk(cfg_root)):
        if "splat.yaml" not in files:
            continue
        mod, syms = import_module(a.rr, dirpath, a.verbose)
        if not syms:
            continue
        with open(os.path.join(OUT_DIR, f"{mod}.txt"), "w", encoding="utf-8", newline="\n") as f:
            f.write(f"# {mod}: names from rood-reverse (CC0-1.0), generated by tools/import_symbols.py\n")
            for addr in sorted(syms):
                nm, src = syms[addr]
                f.write(f"0x{addr:08X} {nm} {src}\n")
        total += len(syms)
    print(f"wrote {total} symbols to {os.path.relpath(OUT_DIR, vsmap.REPO)}")


if __name__ == "__main__":
    main()
