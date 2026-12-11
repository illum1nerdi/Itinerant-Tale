#!/usr/bin/env python3
"""Build the procedural test translation pack from a local text dump.

    python -I tools/dump_text.py "ISO/Vagrant Story (USA).cue"
    python -I tools/make_test_text_pack.py
    PS1_TEXT_PACK=game_assets/text_packs/test  (then run the game)

Every dialogue line becomes "[<n>] Tést line <n>" (keeping the line's leading
position/font codes so the balloon sits where it did) and every item name
"Item <n>". With --long-lines the dialogue is instead one long sentence per
line with no {br}, and the pack carries "#autowrap" so the runtime re-flows it
to each balloon (PS1_TEXT_WRAP; docs/notes/text-packs.md); the default output
folder is then game_assets/text_packs/test-wrap.

With --all (coverage pack, default folder game_assets/text_packs/test-all)
every string of every category becomes a short tag, "#<letter><n>" (D
dialogue, I items, E enemies, H help, P maps, S skills, B battle, M menus),
keeping the line's leading position/font codes and the {int:N}/{hex:N}/{str:N}
codes formatted strings need, and never longer than the original (formatted
templates must not grow; vs_text.cpp). Run the game with it and
PS1_TEXT_COVERAGE=<file>: any English left on screen is a text path packs
don't reach yet, and the file lists which strings were swapped and by which
hook. The pack holds only ids, match keys and these generated lines,
no game text, but it is written to the ignored game_assets/ anyway: it is
derived from the user's dump. The accented 'é' checks the font's Latin-1
glyphs.
"""
from __future__ import annotations

import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_text  # noqa: E402

REPO = dump_text.REPO
LEAD = re.compile(r'^((?:\{(?:font|space|speed|colour):\d+\})*)')
FORMAT_CODE = re.compile(r'\{(?:int|hex|str):\d+\}')
LETTER = {'dialogue': 'D', 'items': 'I', 'enemies': 'E', 'help': 'H', 'maps': 'P',
          'skills': 'S', 'battle': 'B', 'menus': 'M'}


def coverage_tag(cat: str, n: int, orig: str, sp: int) -> str | None:
    """The --all replacement for `orig`, or None to leave it out (empty or
    nothing short enough)."""
    if not orig:
        return None
    lead = LEAD.match(orig).group(1)
    codes = ''.join(FORMAT_CODE.findall(orig))
    limit = len(dump_text.encode(orig, sp))
    for mark in (f"#{LETTER.get(cat, 'M')}{n}", f"#{n}", '#'):
        text = f"{lead}{mark}{codes}"
        if len(dump_text.encode(text, sp)) <= limit and text != orig:
            return text
    return None


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--dump', default=os.path.join(REPO, 'game_assets', 'text_dump', 'USA'))
    ap.add_argument('--out', default=os.path.join(REPO, 'game_assets', 'text_packs', 'test'))
    ap.add_argument('--long-lines', action='store_true',
                    help='over-long unbroken dialogue lines + "#autowrap" (for the wrap check)')
    ap.add_argument('--all', action='store_true',
                    help='coverage pack: every string becomes a short "#<letter><n>" tag')
    args = ap.parse_args(argv)
    if args.all and args.out == os.path.join(REPO, 'game_assets', 'text_packs', 'test'):
        args.out = os.path.join(REPO, 'game_assets', 'text_packs', 'test-all')
    if args.long_lines and args.out == os.path.join(REPO, 'game_assets', 'text_packs', 'test'):
        args.out = os.path.join(REPO, 'game_assets', 'text_packs', 'test-wrap')

    os.makedirs(args.out, exist_ok=True)
    n_dlg = n_item = 0
    n_cat: dict[str, int] = {}
    lines = ["# Procedural test pack (tools/make_test_text_pack.py). No game text.", ""]
    if args.long_lines:
        lines += ["#autowrap", ""]
    for root, _, names in sorted(os.walk(args.dump)):
        for name in sorted(names):
            if not name.endswith('.txt'):
                continue
            cat = os.path.basename(root)
            for eid, fnv, orig, _, sp in dump_text.read_pack_file(os.path.join(root, name)):
                if fnv is None or orig is None:
                    continue
                if args.all:
                    n_cat[cat] = n_cat.get(cat, 0) + 1
                    text = coverage_tag(cat, n_cat[cat], orig, sp)
                    if text is None:
                        continue
                elif cat == 'dialogue':
                    n_dlg += 1
                    lead = LEAD.match(orig).group(1)
                    if args.long_lines:
                        text = (f"{lead}[{n_dlg}] Too long for one row, "
                                f"so it wraps")
                    else:
                        text = f"{lead}[{n_dlg}] Tést line {n_dlg}"
                elif eid.startswith('ITEMNAME.BIN:rec:') and orig:
                    n_item += 1
                    text = f"Item {eid.rsplit(':', 1)[1]}"
                else:
                    continue
                dump_text.encode(text, sp)  # must encode
                lines += [f"@{eid} fnv={fnv:016x}" + (f" sp={sp}" if sp else ''), '>' + text, '']
    with open(os.path.join(args.out, 'test_pack.txt'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(lines))
    if args.all:
        print(f"wrote {args.out}: " + ', '.join(f"{c} {n}" for c, n in sorted(n_cat.items())))
    else:
        print(f"wrote {args.out}: {n_dlg} dialogue lines, {n_item} item names")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
