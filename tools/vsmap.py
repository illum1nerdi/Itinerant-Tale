"""Vagrant Story (USA, SLUS-01040) memory map shared by project tools.

Overlay bases were verified with tools/find_overlay_base.py (jal-target
voting); do not trust ps1Analyzer --scan-overlays guesses for this game.
Paths are relative to the repo root and point into extracted/ (gitignored,
produced by tools/extract_disc.py).
"""
import os

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXTRACTED = os.path.join(REPO, "extracted")

BOOT_EXE = "SLUS_010.40"
BOOT_BASE = 0x80010000      # PS-X EXE t_addr; file has a 2048-byte header
BOOT_HEADER = 0x800

# name -> (path under extracted/, RAM base).  Modules sharing a base are
# mutually exclusive: only one is resident at a time.
OVERLAYS = {
    # main "mode" slot
    "BATTLE":   ("BATTLE/BATTLE.PRG",  0x80068800),
    "TITLE":    ("TITLE/TITLE.PRG",    0x80068800),
    "ENDING":   ("ENDING/ENDING.PRG",  0x80068800),
    # upper slot
    "MAINMENU": ("MENU/MAINMENU.PRG",  0x800F9800),
    "INITBTL":  ("BATTLE/INITBTL.PRG", 0x800F9800),
    "SCREFF2":  ("GIM/SCREFF2.PRG",    0x800F9800),
}
# menu sub-slot (MENUA.PRG is empty on disc)
for _c in "0123456789BCDEF":
    OVERLAYS[f"MENU{_c}"] = (f"MENU/MENU{_c}.PRG", 0x80102800)

# Battle-effect plugins: EFFECT/EFFPURGE.BIN and the non-empty PLG###.BIN
# files all load into the upper slot (0x800F9800), the same slot as MAINMENU,
# INITBTL and SCREFF2.  The slot table at 0x80010000 in the boot EXE is
# {0x80068800, 0x800F9800, 0x80102800, 0x800F9800, 0x800F9800}.  Verified
# with find_overlay_base.py and consistent with rood-reverse's config.
EFFECT_BASE = 0x800F9800
_effect_dir = os.path.join(EXTRACTED, "EFFECT")
if os.path.isdir(_effect_dir):
    for _f in sorted(os.listdir(_effect_dir)):
        if _f.upper().endswith(".BIN") and os.path.getsize(os.path.join(_effect_dir, _f)) > 0:
            OVERLAYS[os.path.splitext(_f)[0].upper()] = (f"EFFECT/{_f}", EFFECT_BASE)


def load_module(name):
    """Return (bytes, ram_base) for 'BOOT' or an overlay name."""
    if name.upper() == "BOOT":
        with open(os.path.join(EXTRACTED, BOOT_EXE), "rb") as f:
            return f.read()[BOOT_HEADER:], BOOT_BASE
    path, base = OVERLAYS[name.upper()]
    with open(os.path.join(EXTRACTED, path), "rb") as f:
        return f.read(), base


def modules_at(addr):
    """Names of modules whose image covers `addr` (several if overlays share a slot)."""
    hits = []
    try:
        data, base = load_module("BOOT")
        if base <= addr < base + len(data):
            hits.append("BOOT")
    except FileNotFoundError:
        pass
    for name, (path, base) in OVERLAYS.items():
        full = os.path.join(EXTRACTED, path)
        if os.path.exists(full) and base <= addr < base + os.path.getsize(full):
            hits.append(name)
    return hits


# Symbol names (tools/symbols/<MODULE>.txt, written by tools/import_symbols.py).
SYMBOLS_DIR = os.path.join(REPO, "tools", "symbols")
_SYMBOLS = {}


def symbols(module):
    """{addr: name} for 'BOOT' or an overlay name; empty if there is no file."""
    module = module.upper()
    if module not in _SYMBOLS:
        table = {}
        path = os.path.join(SYMBOLS_DIR, f"{module}.txt")
        if os.path.exists(path):
            for line in open(path, encoding="utf-8"):
                parts = line.split()
                if len(parts) >= 2 and not line.startswith("#"):
                    table[int(parts[0], 16)] = parts[1]
        _SYMBOLS[module] = table
    return _SYMBOLS[module]


def symbol_name(module, addr):
    """Name for `addr` as seen from code in `module` (its own symbols, then BOOT's)."""
    return symbols(module).get(addr) or symbols("BOOT").get(addr)


def find_symbol(name):
    """[(module, addr)] for every module that defines `name`."""
    mods = ["BOOT"] + list(OVERLAYS)
    return [(m, a) for m in mods for a, n in symbols(m).items() if n == name]


def containing_symbol(module, addr):
    """(name, offset) of the nearest symbol at or below `addr` in `module`, or None."""
    best = None
    for a, n in symbols(module).items():
        if a <= addr and (best is None or a > best[0]):
            best = (a, n)
    return (best[1], addr - best[0]) if best else None
