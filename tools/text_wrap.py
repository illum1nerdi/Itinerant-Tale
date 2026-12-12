#!/usr/bin/env python3
"""Line-width checker and wrapper for translation packs.

    python -I tools/text_wrap.py check game_assets/text_packs/mine "ISO/Vagrant Story (USA).cue"
    python -I tools/text_wrap.py wrap  game_assets/text_packs/mine "ISO/Vagrant Story (USA).cue" --out game_assets/text_packs/mine_wrapped

`check` lists every pack line wider than the balloon its original string was
shown in (exit status 1 if any). `wrap` writes a copy of the pack with {br}
inserted at word boundaries so those lines fit (the runtime can do the same
on the fly: PS1_TEXT_WRAP=1 or a "#autowrap" line in the pack).

The game's glyph widths (BATTLE.PRG's vs_battle_characterWidths) and its
script opcode lengths are read from the user's disc image (or from
extracted/BATTLE/BATTLE.PRG) at run time; nothing derived from them is
committed. The balloon width of a dialogue string comes from the event
script: every initTextBox (opcode 0x10 / 0x13) sets a box's width in
characters (12 px each), and showTextBox (0x11) prints string N in a box. A
string no script shows (menus, items) has no box: by default it is not
checked; with --all it is held to the widest line of its own original (a
rough guide: menus print with other fonts).

`check` also lists formatted templates (strings with {int:N}, {hex:N} or
{str:N} codes) whose translation encodes longer than the original: the game
expands those into fixed-size buffers, so the runtime keeps them in the
original language rather than risk an overrun (vs_text.cpp, printf hook).

The measuring model is rood-reverse's printVariableWidthFont (CC0); the
wrapping twin is ps1Runtime/src/psyq/vs_text_wrap.cpp.
"""
from __future__ import annotations

import argparse
import os
import re
import struct
import sys
import tempfile
import shutil

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_text  # noqa: E402
import extract_disc  # noqa: E402

REPO = dump_text.REPO

GLYPHS_PER_FONT = 0xBD
WIDTH_TABLE_SIZE = 2 * GLYPHS_PER_FONT
PIXELS_PER_BOX_CHAR = 12
SPACE_GLYPH = 0x8F

# BATTLE.PRG: loaded at 0x80068800 (rood-reverse splat.yaml), so a RAM
# address minus that is the file offset.
BATTLE_VRAM = 0x80068800
ADDR_WIDTHS = 0x800EB810          # vs_battle_characterWidths
ADDR_OPCODE_LENGTHS = 0x800E9C30  # opcodeLengths[256]

OP_INIT_TEXT_BOX = 0x10
OP_SHOW_TEXT_BOX = 0x11
OP_INIT_TEXT_BOX_NEAR = 0x13


# --- measuring and wrapping (twin of vs_text_wrap.cpp) -----------------------------

def _glyph_width(widths, b, font):
    if b == SPACE_GLYPH:
        return 6
    idx = b + GLYPHS_PER_FONT * font
    return widths[idx] if idx < WIDTH_TABLE_SIZE else 12


def _inline_width(code, param, widths, font):
    if code == 0xFF:
        return 0
    digits = param // 10 if param >= 10 else 3
    return digits * _glyph_width(widths, 0, font)


def _space_advance(p):
    return p - 256 if p >= 240 else p


def line_widths(data: bytes, widths, font: int = 1) -> list[int]:
    out, x, i = [], 0, 0
    while i < len(data):
        b = data[i]
        if b in (0xE8, 0xE5):
            out.append(x)
            x = 0
            i += 1
        elif b < 0xE5:
            x += _glyph_width(widths, b, font)
            i += 1
        elif b >= 0xEC and i + 1 < len(data):
            p = data[i + 1]
            if b == 0xFA:
                x += _space_advance(p)
            elif b == 0xFB and not (p & 0xF8):
                if p == 6:
                    font = 0
                elif p == 5:
                    font = 1
            elif b in (0xFD, 0xFE, 0xFF):
                x += _inline_width(b, p, widths, font)
            i += 2
        else:
            i += 1
    out.append(x)
    return out


def wrap(data: bytes, widths, max_px: int, word_space: int, font: int = 1):
    """(wrapped bytes, line count of the longest page)."""
    out = bytearray()
    x, content = 0, False
    indent, indent_w = bytearray(), 0
    cand = None  # (pos, len, x_after)
    page_lines = widest = 1
    i, n = 0, len(data)
    while i < n:
        b = data[i]
        if b in (0xE8, 0xE5):
            out.append(b)
            i += 1
            if b == 0xE5:
                page_lines = 1
            else:
                page_lines += 1
                widest = max(widest, page_lines)
            x, content, indent, indent_w, cand = 0, False, bytearray(), 0, None
            continue
        adv, brk, ln = 0, False, 1
        if b < 0xE5:
            adv = _glyph_width(widths, b, font)
            brk = b == SPACE_GLYPH
        elif b >= 0xEC and i + 1 < n:
            p = data[i + 1]
            ln = 2
            if b == 0xFA:
                adv = _space_advance(p)
                brk = bool(word_space) and p == word_space
            elif b == 0xFB and not (p & 0xF8):
                if p == 6:
                    font = 0
                elif p == 5:
                    font = 1
            elif b in (0xFD, 0xFE, 0xFF):
                adv = _inline_width(b, p, widths, font)
        if b == 0xFA and not content and not brk:
            indent += data[i:i + 2]
            indent_w += adv
        if brk and content:
            cand = (len(out), ln, x + adv)
        out += data[i:i + ln]
        i += ln
        x += adv
        if b < 0xE5 and not brk:
            content = True
        if x > max_px and cand:
            pos, cl, x_after = cand
            out[pos:pos + cl] = bytes((0xE8,)) + bytes(indent)
            x = indent_w + (x - x_after)
            cand = None
            page_lines += 1
            widest = max(widest, page_lines)
    return bytes(out), widest


# --- game data (read from the user's disc, never committed) ----------------

class Metrics:
    def __init__(self, widths: bytes, opcode_lengths: bytes):
        self.widths = widths
        self.opcode_lengths = opcode_lengths

    @classmethod
    def from_battle_prg(cls, d: bytes):
        o = ADDR_WIDTHS - BATTLE_VRAM
        p = ADDR_OPCODE_LENGTHS - BATTLE_VRAM
        return cls(bytes(d[o:o + WIDTH_TABLE_SIZE]), bytes(d[p:p + 256]))

    @classmethod
    def load(cls, image: str | None):
        local = os.path.join(REPO, 'extracted', 'BATTLE', 'BATTLE.PRG')
        if image is None and os.path.exists(local):
            return cls.from_battle_prg(open(local, 'rb').read())
        if image is None:
            raise SystemExit("need the disc image (or extracted/BATTLE/BATTLE.PRG)")
        tmp = tempfile.mkdtemp(prefix='text_wrap_')
        try:
            raw = extract_disc.raw_bin(image, tmp)
            with open(raw, 'rb') as f:
                for path, lba, size in extract_disc.list_files(f):
                    if path.endswith('BATTLE/BATTLE.PRG'):
                        d = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
                        return cls.from_battle_prg(d)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        raise SystemExit("BATTLE.PRG not found on the disc")


def script_boxes(m: Metrics, s: bytes) -> dict[int, tuple[int, int]]:
    """{string index: (box chars per line, box lines)} for one event script
    (MPD script section or EVT file) by walking its opcodes. A string shown in
    several boxes keeps the narrowest."""
    if len(s) < 16:
        return {}
    ofs_strings = struct.unpack_from('<H', s, 2)[0]
    boxes: dict[int, tuple[int, int]] = {}
    shown: dict[int, tuple[int, int]] = {}
    p = 16
    while p < min(ofs_strings, len(s)):
        op = s[p]
        ln = m.opcode_lengths[op]
        if ln == 0:
            break  # variable/unknown length: stop rather than guess
        if op in (OP_INIT_TEXT_BOX, OP_INIT_TEXT_BOX_NEAR) and p + 8 <= len(s):
            bid = (s[p + 1] & 0xF) if op == OP_INIT_TEXT_BOX else s[p + 1]
            boxes[bid] = (s[p + 6], s[p + 7])
        elif op == OP_SHOW_TEXT_BOX and p + 3 <= len(s):
            box = boxes.get(s[p + 1])
            if box:
                old = shown.get(s[p + 2])
                if old is None or box[0] < old[0]:
                    shown[s[p + 2]] = box
        p += ln
    return shown


def disc_boxes(m: Metrics, image: str) -> dict[str, tuple[int, int]]:
    """{"<file>:script:<n>": (chars per line, lines)} for every event script on the disc."""
    out: dict[str, tuple[int, int]] = {}
    tmp = tempfile.mkdtemp(prefix='text_wrap_')
    try:
        raw = extract_disc.raw_bin(image, tmp)
        with open(raw, 'rb') as f:
            for path, lba, size in sorted(extract_disc.list_files(f)):
                name = path.rsplit('/', 1)[-1]
                if not (name.endswith('.MPD') or name.endswith('.EVT')):
                    continue
                d = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
                if name.endswith('.MPD'):
                    sec = struct.unpack_from('<6I', d, 0)
                    base, ln = sec[4], sec[5]
                    if not ln:
                        continue
                    s = d[base:base + ln]
                else:
                    s = d
                for k, box in script_boxes(m, s).items():
                    out[f"{name}:script:{k}"] = box
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return out


# --- packs ---------------------------------------------------------------------

def pack_files(folder: str):
    for root, _, names in sorted(os.walk(folder)):
        for n in sorted(names):
            if n.endswith('.txt'):
                yield os.path.join(root, n)


def dump_originals(dump_dir: str | None) -> dict[str, str]:
    """{id: original text} from a local text dump (tools/dump_text.py), for
    packs whose entries have no '<' line."""
    if not dump_dir:
        dump_dir = os.path.join(REPO, 'game_assets', 'text_dump', 'USA')
    out: dict[str, str] = {}
    if os.path.isdir(dump_dir):
        for path in pack_files(dump_dir):
            for eid, _, orig, _, _ in dump_text.read_pack_file(path):
                if orig is not None:
                    out[eid] = orig
    return out


def check_pack(folder: str, m: Metrics, boxes: dict[str, tuple[int, int]],
               originals: dict[str, str] | None = None, include_unboxed: bool = False):
    """[(id, kind, widest px, limit px, lines, box lines)] for every translation
    that does not fit. kind is 'box' (script balloon) or 'orig' (own original)."""
    bad, seen = [], 0
    for path in pack_files(folder):
        for eid, fnv, orig, text, sp in dump_text.read_pack_file(path):
            if orig is None and originals:
                orig = originals.get(eid)
            if text is None or text == orig or (eid not in boxes and (orig is None or not include_unboxed)):
                continue
            try:
                tb = dump_text.encode(text, sp)
                ob = dump_text.encode(orig, sp) if orig is not None else b''
                if orig is None:
                    ob = b''
                
            except ValueError as e:
                bad.append((eid, 'encode', 0, 0, 0, 0, str(e)))
                continue
            seen += 1
            box = boxes.get(eid)
            font = 1
            if box:
                limit, kind, box_lines = box[0] * PIXELS_PER_BOX_CHAR, 'box', box[1]
            else:
                limit, kind, box_lines = max(line_widths(ob, m.widths, font)), 'orig', 0
            widest = max(line_widths(tb, m.widths, font))
            _, lines = wrap(tb, m.widths, limit, sp, font)
            if widest > limit or (box_lines and lines > box_lines):
                bad.append((eid, kind, widest, limit, lines, box_lines, ''))
    return seen, bad


FORMAT_CODE = re.compile(r'\{(?:int|hex|str):\d+\}')


def long_templates(folder: str, originals: dict[str, str] | None = None):
    """[(id, translated bytes, original bytes)] for formatted templates whose
    translation is longer than the original (kept untranslated at run time)."""
    out = []
    for path in pack_files(folder):
        for eid, fnv, orig, text, sp in dump_text.read_pack_file(path):
            if orig is None and originals:
                orig = originals.get(eid)
            if text is None or orig is None or text == orig or not FORMAT_CODE.search(orig):
                continue
            try:
                tb, ob = dump_text.encode(text, sp), dump_text.encode(orig, sp)
            except ValueError:
                continue  # reported by check_pack
            if len(tb) > len(ob):
                out.append((eid, len(tb), len(ob)))
    return out


def cmd_check(args) -> int:
    m = Metrics.load(args.image)
    boxes = disc_boxes(m, args.image) if args.image else {}
    seen, bad = check_pack(args.pack, m, boxes, dump_originals(args.dump), args.all)
    for eid, kind, widest, limit, lines, box_lines, err in bad:
        if kind == 'encode':
            print(f"{eid}: cannot encode: {err}")
        else:
            what = 'balloon' if kind == 'box' else 'original line'
            extra = f"{lines} lines in a {box_lines}-line box" if box_lines and lines > box_lines else ''
            if widest > limit:
                print(f"{eid}: {widest} px > {limit} px ({what})" + (f"; wrapped: {extra}" if extra else ''))
            else:
                print(f"{eid}: fits {limit} px but wrapped needs {extra}")
    print(f"{seen} translated strings checked, {len(bad)} too wide"
          + ('' if boxes else " (no disc image: only original-line widths)"))
    longt = long_templates(args.pack, dump_originals(args.dump))
    for eid, tn, on in longt:
        print(f"{eid}: formatted template is {tn} bytes, the original {on}: "
              f"the game keeps it in the original language (shorten it)")
    if longt:
        print(f"{len(longt)} formatted templates longer than their original")
    return 1 if bad or longt else 0


def cmd_wrap(args) -> int:
    m = Metrics.load(args.image)
    boxes = disc_boxes(m, args.image) if args.image else {}
    out_root = args.out
    originals = dump_originals(args.dump)
    n_changed = 0
    for path in pack_files(args.pack):
        rel = os.path.relpath(path, args.pack)
        dest = os.path.join(out_root, rel)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        eid, sp, orig, lines_out = None, 0, None, []
        with open(path, encoding='utf-8') as f:
            for line in f.read().split('\n'):
                if line.startswith('@'):
                    head = line[1:].split()
                    eid, sp, orig = head[0], 0, None
                    for w in head[1:]:
                        if w.startswith('sp='):
                            sp = int(w[3:])
                elif line.startswith('<'):
                    orig = line[1:]
                elif line.startswith('>') and eid:
                    text = line[1:]
                    if orig is None:
                        orig = originals.get(eid)
                    if text != orig:
                        box = boxes.get(eid)
                        try:
                            tb = dump_text.encode(text, sp)
                            if box:
                                limit = box[0] * PIXELS_PER_BOX_CHAR
                            elif orig is not None:
                                limit = max(line_widths(dump_text.encode(orig, sp), m.widths))
                            else:
                                limit = 0
                            if limit:
                                wb, _ = wrap(tb, m.widths, limit, sp)
                                if wb != tb:
                                    line = '>' + dump_text.decode(wb, sp)[0]
                                    n_changed += 1
                        except ValueError:
                            pass
                lines_out.append(line)
        with open(dest, 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines_out))
    print(f"wrote {out_root}: {n_changed} strings re-flowed")
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    for name, fn in (('check', cmd_check), ('wrap', cmd_wrap)):
        sp = sub.add_parser(name)
        sp.add_argument('pack', help='translation pack folder')
        sp.add_argument('image', nargs='?', help='the disc image (balloon widths and glyph widths)')
        sp.add_argument('--dump', help='text dump folder for packs without "<" lines (default game_assets/text_dump/USA)')
        if name == 'check':
            sp.add_argument('--all', action='store_true',
                            help='also check strings with no balloon (menus, items) against their original line')
        if name == 'wrap':
            sp.add_argument('--out', required=True, help='folder for the wrapped copy')
        sp.set_defaults(fn=fn)
    args = ap.parse_args(argv)
    return args.fn(args)


if __name__ == '__main__':
    raise SystemExit(main())
