#!/usr/bin/env python3
"""Lays a translation file out like en.toml and merges new translations into it.

Rewrites assets/lang/<code>.toml so its tables and keys follow en.toml's order.
Every value already in the file is kept byte for byte (its whole line); new
values come from a merge file (TOML with the same table paths as en.toml, one
or more languages). An id of en.toml that has no translation anywhere is left
out, so check_strings.py reports it. The file's own header comment, its
`review` line and its `# --- section ---` dividers are kept; en.toml's per-key
comments are not copied (they are notes for translators).

    python -I tools/sync_lang.py fr it de es                  # reorder only
    python -I tools/sync_lang.py --merge new.toml fr it de es # new.toml: [fr.settings.label] ...
    python -I tools/sync_lang.py --missing fr                 # list ids still missing
"""
import argparse
import re
import sys
import tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
LANG_DIR = REPO / "assets" / "lang"
EN = LANG_DIR / "en.toml"

TABLE_RE = re.compile(r"^\[([a-z0-9_.]+)\]\s*$")
KEY_RE = re.compile(r"^([a-z0-9_]+)\s*=")
DIVIDER_RE = re.compile(r"^# ---")


def flatten(prefix: str, node, out: dict):
    if isinstance(node, dict):
        for k, v in node.items():
            flatten(f"{prefix}.{k}" if prefix else k, v, out)
    elif isinstance(node, str):
        out[prefix] = node


def toml_str(s: str) -> str:
    out = []
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ord(ch) < 0x20:
            out.append(f"\\u{ord(ch):04x}")
        else:
            out.append(ch)
    return '"' + "".join(out) + '"'


def read_lines(path: Path):
    """(header comment lines, review line, {id: raw line}, {table: divider line before it})."""
    header, review, lines, dividers = [], None, {}, {}
    divider = None
    table = ""
    seen_body = False
    for raw in path.read_text(encoding="utf-8").splitlines():
        m = TABLE_RE.match(raw)
        if m:
            table = m.group(1)
            seen_body = True
            if divider:
                dividers[table] = divider
                divider = None
            continue
        if DIVIDER_RE.match(raw):
            divider = raw
            continue
        if raw.startswith("#"):
            if not seen_body and review is None:
                header.append(raw)
            continue
        k = KEY_RE.match(raw)
        if not k:
            continue
        if not table and k.group(1) == "review":
            review = raw
            continue
        lines[f"{table}.{k.group(1)}" if table else k.group(1)] = raw
    return header, review, lines, dividers


def sync(code: str, merge: dict) -> list:
    path = LANG_DIR / f"{code}.toml"
    header, review, lines, dividers = read_lines(path)
    en_lines = EN.read_text(encoding="utf-8").splitlines()
    out = list(header) + [review or 'review = "machine"', ""]
    table = ""
    missing = []
    divider = None
    pending: list = []  # a table header waiting for its first key
    for raw in en_lines:
        if DIVIDER_RE.match(raw):
            divider = raw
            continue
        m = TABLE_RE.match(raw)
        if m:
            table = m.group(1)
            pending = [""]
            if divider:  # the translation's own wording of en.toml's divider
                pending.append(dividers.get(table, divider))
                divider = None
            pending.append(raw)
            continue
        k = KEY_RE.match(raw)
        if not k or not table:
            continue
        ident = f"{table}.{k.group(1)}"
        if ident in merge:  # a new or corrected translation wins
            line = f"{k.group(1)} = {toml_str(merge[ident])}"
        elif ident in lines:
            line = lines[ident]
        else:
            missing.append(ident)
            continue
        out += pending
        pending = []
        out.append(line)
    text = "\n".join(out).rstrip("\n") + "\n"
    text = re.sub(r"\n{3,}", "\n\n", text)
    tomllib.loads(text)  # must still parse
    path.write_text(text, encoding="utf-8", newline="\n")
    return missing


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("langs", nargs="+")
    ap.add_argument("--merge", type=Path, help="TOML file: [<code>.<table>] key = value")
    ap.add_argument("--missing", action="store_true", help="only list missing ids")
    a = ap.parse_args()
    merged: dict = {}
    if a.merge:
        with open(a.merge, "rb") as f:
            doc = tomllib.load(f)
        for code, node in doc.items():
            flatten("", node, merged.setdefault(code, {}))
    en: dict = {}
    with open(EN, "rb") as f:
        flatten("", tomllib.load(f), en)
    status = 0
    for code in a.langs:
        extra = sorted(set(merged.get(code, {})) - set(en))
        if extra:
            print(f"{code}: not in en.toml: {', '.join(extra)}", file=sys.stderr)
            status = 1
        if a.missing:
            _, _, lines, _ = read_lines(LANG_DIR / f"{code}.toml")
            for i in en:
                if i not in lines:
                    print(f"{code}: {i}")
            continue
        missing = sync(code, merged.get(code, {}))
        print(f"{code}: {len(missing)} id(s) still missing" + (f": {', '.join(missing[:8])}..." if missing else ""))
    return status


if __name__ == "__main__":
    sys.exit(main())
