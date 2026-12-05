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
