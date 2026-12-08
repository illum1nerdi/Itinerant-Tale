#!/usr/bin/env python3
"""Dump every game string from the user's Vagrant Story disc to editable text.

    python -I tools/dump_text.py "ISO/Vagrant Story (USA).cue"
    python -I tools/dump_text.py IMAGE --verify       # round-trip check only

Reads the disc image with tools/extract_disc.py's reader and writes UTF-8
files to the ignored game_assets/text_dump/<release>/ (never commit them: the
text is Square Enix's). One file per source block group, one entry per string:

    @MAP001.MPD:script:3 fnv=0123456789abcdef sp=6
    <the original text, control codes as {tags}
    >the same text: edit this line to translate

The id is <disc file>:<block>:<index>. fnv is FNV-1a 64 of the original
encoded bytes (without the 0xE7 terminator); sp=6 says a plain space in this
entry is the {space:6} gap dialogue uses between words. The runtime's translation-pack
loader (ps1Runtime src/psyq/vs_text.cpp) matches strings by it, so a pack
needs only the `@` header and the `>` line. A `<` line is a translator's
reference and is ignored by the runtime.

Sources (formats and table offsets from rood-reverse, CC0):
  * event dialogue: the string table of every EVENT/*.EVT and of the script
    section of every MAP/*.MPD;
  * item names (MENU/ITEMNAME.BIN, 24-byte records), item help
    (ITEMHELP.BIN), MENU12.BIN, MCMAN.BIN;
  * enemy names (SMALL/MON.BIN, 28-byte names) and descriptions;
  * the Quick Manual (SMALL/HELP*.HF0);
  * menu, map-name, skill/spell, battle-status and door tables inside
    BATTLE.PRG, MENU*.PRG and SLUS_010.40.

The encoding (rood-reverse tools/etc/vsString.py): one byte per glyph,
0xE7 ends a string, 0xE8 is a line break, 0xEC/0xF8-0xFF take one operand
byte, 0xED-0xF7 pick a glyph from a Japanese page. Every byte that is not a
known glyph is kept as a {xNN} tag, so decode(encode()) is exact.
"""
from __future__ import annotations

import argparse
import collections
import os
import shutil
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_disc  # noqa: E402

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# --- the character table -------------------------------------------------

_T = [
    '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', 'A', 'B', 'C', 'D', 'E', 'F',
    'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V',
    'W', 'X', 'Y', 'Z', 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l',
    'm', 'n', 'o', 'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', 'Œ', 'À',
    'Á', 'Â', 'Ä', 'Ç', 'È', 'É', 'Ê', 'Ë', 'Ì', 'Í', 'Î', 'Ï', 'Ò', 'Ó', 'Ô', 'Ö',
    'Ù', 'Ú', 'Û', 'Ü', 'ß', 'œ', 'à', 'á', 'â', 'ä', 'ç', 'è', 'é', 'ê', 'ë', 'ì',
    'í', 'î', 'ï', 'ò', 'ó', 'ô', 'ö', 'ù', 'ú', 'û', 'ü',
]
GLYPHS: dict[int, str] = {i: c for i, c in enumerate(_T)}
# Row 0x80 (rood-reverse's table): six unused cells, then these.
_ROW80 = ['', '', '', '', '', '', '„', '‼', '≠', '≦', '≧', '÷', '·', '—', '⋯', ' ']
GLYPHS.update({0x80 + i: c for i, c in enumerate(_ROW80) if c})
GLYPHS.update({
    0x90: '!', 0x91: '"', 0x92: '#', 0x93: '$', 0x94: '%', 0x95: '&', 0x96: "'", 0x97: '(',
    0x98: ')', 0x99: '=', 0x9A: '@', 0x9B: '[', 0x9C: ']', 0x9D: ';', 0x9E: ':', 0x9F: ',',
    0xA0: '.', 0xA1: '/', 0xA2: '\\', 0xA3: '<', 0xA4: '>', 0xA5: '?', 0xA6: '_', 0xA7: '-',
    0xA8: '+', 0xA9: '*', 0xAA: '`', 0xAD: '♪', 0xAE: '△', 0xAF: '□',
    0xB0: '○', 0xB1: '×', 0xB2: '←', 0xB3: '→', 0xB4: '↑', 0xB5: '↓', 0xB7: '★',
    0xB8: '◼', 0xB9: '~',
})

# Named single bytes (tags without operands).
NAMED = {
    0xB6: 'Lv',      # the one-cell "Lv." glyph
    0xAB: 'lbrace',  # '{' and '}' are glyphs; tags use the braces
    0xAC: 'rbrace',
    0xE5: 'page',    # vs_char_nonPrinting
    0xE6: 'wait',    # vs_char_confirm: the ▼ prompt
    0xE8: 'br',      # line break
    0xEB: 'pad',     # 2-byte alignment filler
}
# One-operand codes.
OPS = {
    0xEC: 'ctl', 0xF8: 'speed', 0xF9: 'sfx', 0xFA: 'space', 0xFB: 'font',
    0xFD: 'hex', 0xFE: 'int', 0xFF: 'str',
}
JP_FIRST, JP_LAST = 0xED, 0xF7  # two-byte glyphs from the Japanese pages
TERM = 0xE7

CHAR_OF = {c: b for b, c in GLYPHS.items()}
NAMED_OF = {n: b for b, n in NAMED.items()}
OPS_OF = {n: b for b, n in OPS.items()}
OPS_OF['colour'] = 0xFB
OPS_OF['color'] = 0xFB


def word_space(data: bytes) -> int:
    """The {space:N} width a string uses between words, if it is written that
    way (dialogue is: 0xFA 6, never the 0x8F space glyph), else 0. The dump
    then shows those as plain spaces and records sp=N with the entry."""
    if 0x8F in data:
        return 0
    i, seen = 0, collections.Counter()
    while i + 1 < len(data):
        b = data[i]
        if b == 0xFA:
            seen[data[i + 1]] += 1
        i += 2 if (b in OPS or JP_FIRST <= b <= JP_LAST) else 1
    return 6 if seen[6] else 0


def decode(data: bytes, sp: int = 0) -> tuple[str, list[int]]:
    """Text for `data` (no terminator), and the bytes that became {xNN} tags.
    With `sp`, {space:sp} reads as ' ' (and the 0x8F glyph as {sp})."""
    out, unknown = [], []
    i = 0
    while i < len(data):
        b = data[i]
        if sp and b == 0xFA and i + 1 < len(data) and data[i + 1] == sp:
            out.append(' ')
            i += 2
        elif sp and b == 0x8F:
            out.append('{sp}')
            i += 1
        elif b in GLYPHS:
            out.append(GLYPHS[b])
            i += 1
        elif b in NAMED:
            out.append('{%s}' % NAMED[b])
            i += 1
        elif (b in OPS or JP_FIRST <= b <= JP_LAST) and i + 1 < len(data):
            n = data[i + 1]
            if b in OPS:
                name = OPS[b]
                if b == 0xFB and n <= 3:
                    name = 'colour'
                out.append('{%s:%d}' % (name, n))
            else:
                out.append('{k%d:%d}' % (b - JP_FIRST, n))
            i += 2
        else:
            out.append('{x%02X}' % b)
            unknown.append(b)
            i += 1
    return ''.join(out), unknown


def encode(text: str, sp: int = 0) -> bytes:
    """Bytes for `text` (no terminator). Raises ValueError on bad input.
    With `sp`, ' ' is {space:sp}; {sp} is always the 0x8F space glyph."""
    out = bytearray()
    i = 0
    while i < len(text):
        c = text[i]
        if c == '{':
            j = text.find('}', i)
            if j < 0:
                raise ValueError(f"unterminated tag at {i}: {text!r}")
            tag = text[i + 1:j]
            i = j + 1
            name, _, arg = tag.partition(':')
            if not arg and name == 'sp':
                out.append(0x8F)
            elif not arg and name in NAMED_OF:
                out.append(NAMED_OF[name])
            elif arg and name in OPS_OF:
                out += bytes((OPS_OF[name], int(arg, 0) & 0xFF))
            elif arg and name[:1] == 'k' and name[1:].isdigit():
                out += bytes((JP_FIRST + int(name[1:]), int(arg, 0) & 0xFF))
            elif not arg and name[:1] == 'x' and len(name) == 3:
                out.append(int(name[1:], 16))
            else:
                raise ValueError(f"unknown tag {{{tag}}}")
            continue
        if c == ' ' and sp:
            out += bytes((0xFA, sp))
            i += 1
            continue
        if c == '\n':
            out.append(0xE8)
            i += 1
            continue
        b = CHAR_OF.get(c)
        if b is None:
            raise ValueError(f"no glyph for {c!r} (U+{ord(c):04X})")
        out.append(b)
        i += 1
    return bytes(out)


def fnv64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def cstr(d: bytes, off: int) -> bytes:
    end = d.find(bytes((TERM,)), off)
    return d[off:end if end >= 0 else len(d)]


# --- blocks ----------------------------------------------------------------

class Block:
    """A run of strings in one file, and how to rebuild its bytes."""

    def __init__(self, file, name, kind, start, raw, strings, extra=None):
        self.file, self.name, self.kind = file, name, kind
        self.start, self.raw = start, raw  # raw: the original block bytes
        self.strings = strings              # encoded strings, no terminator
        self.extra = extra or {}

    def rebuild(self, strings=None) -> bytes:
        s = self.strings if strings is None else strings
        if self.kind == 'fixed':
            n = self.extra['size']
            out = bytearray()
            for k, t in enumerate(s):
                rec = bytearray(t + bytes((TERM,)))
                if len(rec) > n:
                    raise ValueError(f"{self.file}:{self.name}:{k} longer than {n - 1} bytes")
                fill = self.extra['tails'][k]  # original bytes after the terminator
                rec += fill[len(rec) - (n - len(fill)):] if len(rec) < n else b''
                out += bytes(rec[:n]).ljust(n, b'\0')
            return bytes(out)
        if self.kind == 'table':
            out = build_table(s, self.extra)
            tail = self.extra.get('tail', b'')
            if len(out) == self.extra['end'] + (self.extra['end'] & 1):
                return out + tail  # the original alignment filler
            if tail:  # sized blocks (script sections) stay 4-byte aligned
                out += bytes(-len(out) % 4)
            return out
        raise ValueError(self.kind)


def parse_table(d: bytes, base: int, first: int = 0):
    """A rood-reverse string_table: u16 offsets (in halfwords, from `base`);
    the first offset doubles as the count unless `first` says where they start.
    Returns (strings, layout) or None if it doesn't look like one."""
    if base + 2 > len(d):
        return None
    if first:
        count = struct.unpack_from('<H', d, base)[0]
        ofs_at = base + first
    else:
        count = struct.unpack_from('<H', d, base)[0]
        ofs_at = base
    if count == 0 or ofs_at + 2 * count > len(d):
        return None
    offs = list(struct.unpack_from('<%dH' % count, d, ofs_at))
    head = (first + 2 * count) if first else 2 * count
    strings, ends = [], []
    for o in offs:
        p = base + 2 * o
        if p >= len(d) or 2 * o < head:
            return None
        t = cstr(d, p)
        strings.append(t)
        ends.append(p + len(t) + 1)
    # Layout order is the original offset order; `filler` keeps, per string,
    # the bytes between its terminator and the next string (alignment
    # padding, 0xEB or 0x00, sometimes an unreferenced halfword).
    order = sorted(set(offs))
    filler = {}
    for i, o in enumerate(order):
        t_end = base + 2 * o + len(cstr(d, base + 2 * o)) + 1
        nxt = base + 2 * order[i + 1] if i + 1 < len(order) else None
        if nxt is None:
            nxt = t_end + (t_end - base & 1)
        filler[o] = d[t_end:nxt] if nxt >= t_end else None  # None: overlaps
    return strings, {'offs': offs, 'first': first, 'count': count, 'order': order,
                     'filler': filler, 'end': max(ends) - base}


def build_table(strings, lay) -> bytes:
    """Lay the strings out after the offset table in their original order,
    each ended by 0xE7 and followed by its original filler (re-padded to 2
    bytes with 0xEB when its length changed); shared offsets stay shared."""
    first, count = lay['first'], len(strings)
    head = (first + 2 * count) if first else 2 * count
    out = bytearray(head)
    if first:
        struct.pack_into('<H', out, 0, count)
    text_of = {}
    for k, o in enumerate(lay['offs']):
        text_of.setdefault(o, strings[k])
    new_of = {}
    for o in lay['order']:
        new_of[o] = len(out) // 2
        out += text_of[o] + bytes((TERM,))
        fill = lay['filler'].get(o) or b''
        if (len(out) + len(fill)) & 1:
            fill = fill[:-1] if fill else bytes((0xEB,))
        out += fill
    struct.pack_into('<%dH' % count, out, first if first else 0,
                     *[new_of[o] for o in lay['offs']])
    return bytes(out)


def table_block(file, name, d, base, first=0, size=None):
    r = parse_table(d, base, first)
    if r is None:
        return None
    strings, lay = r
    end = lay['end'] + (lay['end'] & 1)
    if size is not None:
        lay['tail'] = d[base + end:base + size] if size > end else b''
        end = max(size, end)
    return Block(file, name, 'table', base, d[base:base + end], strings, lay)


def fixed_block(file, name, d, base, size, count, stride=None):
    """`count` records of `size` bytes, `stride` apart (default `size`)."""
    stride = stride or size
    strings, tails = [], []
    for k in range(count):
        rec = d[base + k * stride: base + k * stride + size]
        t = cstr(rec, 0)
        strings.append(t)
        tails.append(rec[len(t) + 1:])
    raw = b''.join(d[base + k * stride: base + k * stride + size] for k in range(count))
    return Block(file, name, 'fixed', base, raw, strings,
                 {'size': size, 'tails': tails, 'stride': stride})


# Table offsets inside the program files (rood-reverse config/*/splat.yaml).
PRG_TABLES = {
    'BATTLE.PRG': [(0x82068, 'statusStrings'), (0x831DC, 'menuStrings'),
                   (0x835DC, 'doorStrings')],
    'MENU0.PRG': [(0x2258, 'magic'), (0x3594, 'teleportation')],
    'MENU1.PRG': [(0xC78, 'strings')],
    'MENU2.PRG': [(0x1E90, 'battleAbilities'), (0x26D8, 'battleAbilitiesMenu')],
    'MENU3.PRG': [(0x6BB8, 'menuText')],
    'MENU4.PRG': [(0x4C48, 'status')],
    'MENU5.PRG': [(0x5BFC, 'mapNames'), (0x5E30, 'connectingMaps'), (0x60B0, 'doors'),
                  (0x64C4, 'paling')],
    'MENU7.PRG': [(0x81B0, 'container')],
    'MENU8.PRG': [(0x2D58, 'menu'), (0x35B4, 'rename')],
    'MENU9.PRG': [(0x5D20, 'menuText'), (0x5D64, 'rankText'), (0x5EE4, 'titleText'),
                  (0x61BC, 'titleDescriptions'), (0x67DC, 'statHeaders'),
                  (0x6A00, 'statDescriptions'), (0x6D98, 'timeAttacks'),
                  (0x6E0C, 'timeAttackDescriptions'), (0x6FDC, 'miscInfo')],
    'MENUB.PRG': [(0x7A80, 'menuText')],
    'MENUD.PRG': [(0x6D2C, 'menuText')],
    'MENUE.PRG': [(0x2654, 'menuText')],
    'SLUS_010.40': [(0x405CC, 'actorNames')],
}
PRG_FIXED = {'BATTLE.PRG': [(0x83758, 'keyStrings', 24, (0x83A58 - 0x83758) // 24)]}


def script_block(file, name, d, base):
    """The string table of an event script (an EVT, or an MPD's script
    section): u16 length, u16 strings, u16 shapes, u16 vibration, 8 zeros."""
    if base + 16 > len(d):
        return None
    ln, ofs_s, ofs_sh, _ = struct.unpack_from('<4H', d, base)
    if ln == 0 or ofs_sh <= ofs_s or base + ofs_sh > len(d):
        return None
    return table_block(file, name, d, base + ofs_s, size=ofs_sh - ofs_s)


def category(file, block):
    if file.endswith('.MPD') or file.endswith('.EVT'):
        return 'dialogue'
    if file in ('ITEMNAME.BIN', 'ITEMHELP.BIN') or block == 'keyStrings':
        return 'items'
    if file == 'MON.BIN':
        return 'enemies'
    if file.endswith('.HF0'):
        return 'help'
    if block in ('mapNames', 'connectingMaps', 'doors', 'doorStrings'):
        return 'maps'
    if block in ('magic', 'battleAbilities', 'battleAbilitiesMenu'):
        return 'skills'
    if block in ('statusStrings', 'status'):
        return 'battle'
    return 'menus'


def blocks_of(path, d):
    """Every string block in one disc file."""
    name = path.rsplit('/', 1)[-1]
    out = []
    if name.endswith('.EVT'):
        if len(d) >= 2 and struct.unpack_from('<H', d, 0)[0]:
            out.append(script_block(name, 'script', d, 0))
    elif name.endswith('.MPD'):
        sec = struct.unpack_from('<6I', d, 0)
        ptr, ln = sec[4], sec[5]
        if ln:
            out.append(script_block(name, 'script', d, ptr))
    elif name == 'ITEMNAME.BIN':
        out.append(fixed_block(name, 'rec', d, 0, 24, len(d) // 24))
    elif name in ('ITEMHELP.BIN', 'MENU12.BIN', 'MCMAN.BIN'):
        out.append(table_block(name, 'table', d, 0, size=len(d)))
    elif name == 'MON.BIN':
        out.append(fixed_block(name, 'name', d, 16, 28, 150, stride=44))
        out.append(table_block(name, 'desc', d, 150 * 44, size=len(d) - 150 * 44))
    elif name.endswith('.HF0'):
        n = struct.unpack_from('<I', d, 0)[0]
        out.append(table_block(name, 'text', d, 16, first=2, size=n))
    elif name in PRG_TABLES or name in PRG_FIXED:
        for base, blk in PRG_TABLES.get(name, []):
            out.append(table_block(name, blk, d, base))
        for base, blk, size, count in PRG_FIXED.get(name, []):
            out.append(fixed_block(name, blk, d, base, size, count))
    return [b for b in out if b is not None]


def wanted(path):
    name = path.rsplit('/', 1)[-1]
    if path.endswith('.EVT') or path.endswith('.MPD') or path.endswith('.HF0'):
        return True
    return name in PRG_TABLES or name in PRG_FIXED or name in (
        'ITEMNAME.BIN', 'ITEMHELP.BIN', 'MENU12.BIN', 'MCMAN.BIN', 'MON.BIN')


def read_blocks(image):
    """(release, [Block]) for the disc image."""
    tmp = tempfile.mkdtemp(prefix='dump_text_')
    try:
        raw = extract_disc.raw_bin(image, tmp)
        with open(raw, 'rb') as f:
            listing = extract_disc.list_files(f)
            release = 'USA' if any(p.endswith('SLUS_010.40') for p, _, _ in listing) else 'unknown'
            blocks = []
            for path, lba, size in sorted(listing):
                if not wanted(path):
                    continue
                d = extract_disc.read_user(f, lba, (size + 2047) // 2048)[:size]
                blocks += blocks_of(path, d)
        return release, blocks
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def entry_id(b: Block, k: int) -> str:
    return f"{b.file}:{b.name}:{k}"


def verify(blocks):
    """Round-trip every string and every block. Returns (strings, string
    failures, blocks, block failures)."""
    nstr = sfail = bfail = 0
    bad_blocks = []
    for b in blocks:
        for t in b.strings:
            nstr += 1
            sp = word_space(t)
            text, _ = decode(t, sp)
            if encode(text, sp) != t:
                sfail += 1
        texts = [encode(decode(t, word_space(t))[0], word_space(t)) for t in b.strings]
        if b.rebuild(texts) != b.raw:
            bfail += 1
            bad_blocks.append(f"{b.file}:{b.name}")
    return nstr, sfail, len(blocks), bfail, bad_blocks


def write_dump(release, blocks, out_root):
    out = os.path.join(out_root, release)
    if os.path.isdir(out):
        shutil.rmtree(out)
    per_cat = collections.Counter()
    unknown = collections.Counter()
    files = collections.defaultdict(list)
    for b in blocks:
        cat = category(b.file, b.name)
        files[(cat, b.file)].append(b)
    for (cat, fname), bl in sorted(files.items()):
        os.makedirs(os.path.join(out, cat), exist_ok=True)
        lines = [f"# Itinerant Tale text dump: {fname} ({release}). Edit the '>' lines;",
                 "# tags: {br} line break, {wait} prompt, {page}, {colour:N}, {speed:N},",
                 "# {space:N}, {str:N}/{int:N}/{hex:N} arguments, {xNN} raw byte. Never commit.", ""]
        for b in bl:
            lines.append(f"## block {b.name} @0x{b.start:X} ({b.kind}, {len(b.strings)} strings)")
            for k, t in enumerate(b.strings):
                sp = word_space(t)
                text, unk = decode(t, sp)
                for u in unk:
                    unknown[u] += 1
                per_cat[cat] += 1
                lines += [f"@{entry_id(b, k)} fnv={fnv64(t):016x}" + (f" sp={sp}" if sp else ''), '<' + text, '>' + text, '']
        with open(os.path.join(out, cat, fname + '.txt'), 'w', encoding='utf-8', newline='\n') as f:
            f.write('\n'.join(lines))
    return out, per_cat, unknown


# --- pack files ---------------------------------------------------------------

def read_pack_file(path):
    """[(id, fnv, original or None, translation or None, sp)] from a dump/pack file."""
    entries, cur = [], None
    with open(path, encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n').rstrip('\r')
            if line.startswith('@'):
                head = line[1:].split()
                fnv, sp = None, 0
                for w in head[1:]:
                    if w.startswith('fnv='):
                        fnv = int(w[4:], 16)
                    elif w.startswith('sp='):
                        sp = int(w[3:])
                cur = [head[0], fnv, None, None, sp]
                entries.append(cur)
            elif cur is not None and line.startswith('<'):
                cur[2] = line[1:]
            elif cur is not None and line.startswith('>'):
                cur[3] = line[1:]
    return [tuple(e) for e in entries]


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('image', help='the disc image (any format the runtime reads)')
    ap.add_argument('--out', default=os.path.join(REPO, 'game_assets', 'text_dump'))
    ap.add_argument('--verify', action='store_true', help='round-trip check only, write nothing')
    ap.add_argument('--reimport', metavar='DIR',
                    help='re-encode the > lines of a dump folder and check every block rebuilds byte-identically')
    args = ap.parse_args(argv)

    release, blocks = read_blocks(args.image)
    nstr, sfail, nblk, bfail, bad = verify(blocks)
    print(f"release {release}: {nstr} strings in {nblk} blocks; "
          f"string round-trip failures {sfail}, block rebuild failures {bfail}")
    for b in bad[:20]:
        print('  block differs:', b)
    if args.reimport:
        return reimport(blocks, args.reimport)
    if args.verify:
        return 0 if sfail == 0 and bfail == 0 else 1
    out, per_cat, unknown = write_dump(release, blocks, args.out)
    print(f"wrote {out}")
    for cat, n in sorted(per_cat.items()):
        print(f"  {cat:9s} {n:6d} strings")
    if unknown:
        print("  unknown bytes kept as {xNN}: " +
              ', '.join(f"{b:02X}x{n}" for b, n in sorted(unknown.items())))
    return 0 if sfail == 0 and bfail == 0 else 1


def reimport(blocks, folder):
    """Re-encode every '>' line of a dump and rebuild each block from it."""
    by_id = {}
    for root, _, names in os.walk(folder):
        for n in names:
            if n.endswith('.txt'):
                for eid, fnv, orig, tr, sp in read_pack_file(os.path.join(root, n)):
                    by_id[eid] = (tr, sp)
    same = diff = missing = 0
    for b in blocks:
        texts = []
        for k, t in enumerate(b.strings):
            e = by_id.get(entry_id(b, k))
            if e is None or e[0] is None:
                missing += 1
                texts.append(t)
            else:
                texts.append(encode(e[0], e[1]))
        if b.rebuild(texts) == b.raw:
            same += 1
        else:
            diff += 1
    print(f"re-import: {same} blocks byte-identical, {diff} differ, {missing} strings missing")
    return 0 if diff == 0 and missing == 0 else 1


if __name__ == '__main__':
    raise SystemExit(main())
