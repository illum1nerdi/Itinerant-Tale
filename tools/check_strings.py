#!/usr/bin/env python3
"""Keeps the host string table and the code in step (docs/notes/international.md section 6).

Checks, with plain text scanning (a heuristic, not a parser):

  1. Every id passed to tr("...") / trn("...") exists in assets/lang/en.toml
     (trn needs <id>_one and <id>_other).
  2. Every id in en.toml is used somewhere in the runtime sources: as a tr() /
     trn() argument, or as a bare string literal equal to the id (the id arrays
     in settings_menu.cpp, ternaries, ...).
  3. A literal that looks like an id (first part names a group of en.toml) but is
     not in en.toml is a typo.
  5. Every translation (assets/lang/<code>.toml) has exactly the ids of en.toml
     (plus a `review` flag), the same {placeholders} in each, and only
     characters the host font draws; osd.* and chest.* (the game's upper-case
     fonts) are plain ASCII.
  4. No raw English literal reaches a menu or draw call: Row/View labels,
     headings, footnotes, prompt labels, body paragraphs, drawText arguments,
     disc-check messages, OSD banners, the debug info lines.  Add
     `// check_strings: ok` to a line that is deliberately not translatable
     (a symbol, a file name, ...).

Developer log lines (fmt::print) and game text (item and room names) are not
checked: they never use tr().

    python -I tools/check_strings.py            # exit 1 on any problem
    python -I tools/check_strings.py --quiet    # only the problems
"""
import argparse
import re
import sys
import tomllib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
EN = REPO / "assets" / "lang" / "en.toml"
LANG_DIR = REPO / "assets" / "lang"
LANGS = ["fr", "it", "de", "es", "ja"]  # the translations
# Non-ASCII letters the host menu font (ui/menu.cpp) can draw.
FONT_EXTRA = set("àáâäèéêëìíîïòóôöùúûüñçßÀÁÂÄÈÉÊËÌÍÎÏÒÓÔÖÙÚÛÜÑÇ¡¿")
# The bundled Japanese glyphs (ui/menu.cpp draws them for any code point
# beyond the Latin font): what ja.toml may use besides ASCII.
CJK_FONT = REPO / "third_party" / "fonts" / "mplus" / "mplus_j10r.txt"
CJK_CHARS = {chr(int(l.split()[0], 16)) for l in CJK_FONT.read_text(encoding="ascii").splitlines()
             if l and not l.startswith("#")} if CJK_FONT.exists() else set()
# The game's own upper-case fonts (the chest labels) and the banner font have no accents.
ASCII_ONLY_GROUPS = {"osd", "chest"}
SRC_ROOTS = [REPO / "ps1recomp" / "ps1Runtime" / "src", REPO / "ps1recomp" / "ps1Runtime" / "include"]
# The strings module itself only mentions ids in comments and tests.
SKIP = {"strings.cpp", "strings.h"}

# Files whose literals reach the screen, and so get the literal check (4).
LITERAL_FILES = [
    "src/ui/first_boot.cpp",
    "src/ui/settings_menu.cpp",
    "src/ui/debug_menu.cpp",
    "src/ui/game_files_page.cpp",
    "src/main_host.cpp",
    "src/psyq/vs_chest.cpp",
    "src/gpu/osd.cpp",
    "src/cdrom/game_files.cpp",
]

OK_MARK = "check_strings: ok"
ID_RE = re.compile(r"^[a-z][a-z0-9_]*(\.[a-z0-9_]+)+$")
NOT_IDS = (".toml", ".png", ".txt", ".mcd", ".cpp", ".h", ".log", ".bin", ".cue", ".json", ".exe")

# (regex, what) -- a match on a comment-stripped line is a raw literal.
LITERAL_PATTERNS = [
    (r'\.(?:label|heading|title|footnote|message)\s*=\s*"[^"]', "row/view text"),
    (r'\{icons\.\w+(?:,\s*icons\.\w+)*\}\s*,\s*"', "prompt label"),
    (r'\bPrompt\s*\{[^;]*\}\s*,\s*"[^"]', "prompt label"),
    (r'\bbody\.push_back\(\s*"[^"]', "body paragraph"),
    (r'\bbody\s*=\s*\{\s*"[^"]', "body paragraph"),
    (r'\bdrawText\([^;]*?"[^"\[]{2,}"', "drawText literal"),
    (r'\bfilesProblem\s*=\s*(?:fmt::format\(\s*)?"[^"]', "game-files message"),
    (r'\bout\.push_back\(\s*"[^"]', "debug info line"),
    (r'\bcase\s+OsdBanner::\w+:\s*return\s*"[^"]', "OSD banner"),
    (r'\b(?:choice|picker|action|onOff|list|number)\(\s*"(?![a-z][a-z0-9_]*\.)', "label that is not an id"),
    (r'\bentries_\.push_back\(\{[^;]*?,\s*"[^"]', "list entry label"),
    (r'\bfmt::format\(\s*"[^"{]*[A-Za-z]{3,}[^"]*"', "formatted English text (use tr)"),
]
# fmt::format is only checked where it builds user-facing messages.
FMT_FILES = {"src/cdrom/game_files.cpp"}


def strip_comments(line: str) -> str:
    """Drops a trailing // comment that is outside any string literal."""
    in_str = False
    i = 0
    while i < len(line):
        c = line[i]
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == '"':
                in_str = False
        else:
            if c == '"':
                in_str = True
            elif c == "/" and line[i : i + 2] == "//":
                return line[:i]
        i += 1
    return line


def flatten(prefix: str, node, out: dict):
    if isinstance(node, dict):
        for k, v in node.items():
            flatten(f"{prefix}.{k}" if prefix else k, v, out)
    elif isinstance(node, str):
        out[prefix] = node


# While translation work is on hold, an id missing from a translation is a note,
# not a failure (the runtime falls back to English, ui/strings.cpp lookup). The
# hold of 2026-12-08 was lifted by the user on 2026-12-10, so a missing
# translation fails again: add it with tools/sync_lang.py --merge.
TRANSLATIONS_ON_HOLD = False
NOTES: list = []

def check_languages(en: dict) -> list:
    """Every translation has every id, the same placeholders, and drawable text."""
    problems = []

    def ph(v: str) -> list:
        return sorted(re.findall(r"\{([a-z_]+)\}", v.replace("{{", "").replace("}}", "")))

    for code in LANGS:
        path = LANG_DIR / f"{code}.toml"
        if not path.exists():
            problems.append(f"{path.name}: missing")
            continue
        with open(path, "rb") as f:
            doc = tomllib.load(f)
        if doc.get("review") not in ("machine", "native"):
            problems.append(f'{path.name}: needs review = "machine" or "native" at the top')
        doc.pop("review", None)
        ids: dict = {}
        flatten("", doc, ids)
        for i in sorted(en):
            if i not in ids:
                (NOTES if TRANSLATIONS_ON_HOLD else problems).append(f"{path.name}: {i}: missing")
            elif not set(ph(ids[i])) <= set(ph(en[i])):
                # (a translation may leave one out when its wording doesn't need it)
                problems.append(f"{path.name}: {i}: placeholders {ph(ids[i])} not in {ph(en[i])}")
            elif not ids[i].strip():
                problems.append(f"{path.name}: {i}: empty")
        for i in sorted(ids):
            if i not in en:
                problems.append(f"{path.name}: {i}: not in en.toml")
        for i, v in ids.items():
            ascii_only = i.split(".")[0] in ASCII_ONLY_GROUPS
            for ch in v:
                if ord(ch) < 128:
                    continue
                drawable = FONT_EXTRA | (CJK_CHARS if code == "ja" else set())
                if ascii_only or ch not in drawable:
                    problems.append(f"{path.name}: {i}: {ch!r} cannot be drawn there")
                    break
    return problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--quiet", action="store_true")
    a = ap.parse_args()

    ids: dict = {}
    with open(EN, "rb") as f:
        flatten("", tomllib.load(f), ids)
    groups = {i.split(".")[0] for i in ids}
    problems = []

    # Placeholders in a value must be well formed.
    for i, v in ids.items():
        stripped = v.replace("{{", "").replace("}}", "")
        for m in re.finditer(r"[{}]", stripped):
            pass
        if re.search(r"\{[^a-z_}]|\{[a-z_]*$", stripped) or stripped.count("{") != stripped.count("}"):
            problems.append(f"{EN.name}: {i}: malformed placeholder in {v!r}")

    used: set = set()
    files = []
    for root in SRC_ROOTS:
        files += sorted(p for p in root.rglob("*") if p.suffix in (".cpp", ".h") and p.name not in SKIP)

    call_re = re.compile(r'\b(tr|trn)\(\s*"([^"]+)"')
    lit_re = re.compile(r'"([^"\\]*)"')
    for path in files:
        rel = path.relative_to(REPO / "ps1recomp" / "ps1Runtime").as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for n, raw in enumerate(text.splitlines(), 1):
            line = strip_comments(raw)
            if OK_MARK in raw:
                continue
            for m in call_re.finditer(line):
                fn, ident = m.groups()
                if fn == "trn":
                    for suf in ("_one", "_other"):
                        used.add(ident + suf)
                        if ident + suf not in ids:
                            problems.append(f"{rel}:{n}: trn(\"{ident}\") needs {ident}{suf} in en.toml")
                else:
                    used.add(ident)
                    if ident not in ids:
                        problems.append(f"{rel}:{n}: tr(\"{ident}\") is not in en.toml")
            for m in lit_re.finditer(line):
                s = m.group(1)
                if ID_RE.match(s) and not s.endswith(NOT_IDS):
                    if s in ids:
                        used.add(s)
                    elif s.split(".")[0] in groups and not call_re.search(line):
                        problems.append(f"{rel}:{n}: \"{s}\" looks like a string id but is not in en.toml")
            if rel in LITERAL_FILES:
                # The ids inside tr()/trn() are not literals to translate.
                bare = re.sub(r'(?:tr|trn)\(\s*"[^"]*"', "tr(ID", line)
                for rx, what in LITERAL_PATTERNS:
                    if what.startswith("formatted") and rel not in FMT_FILES:
                        continue
                    if what.startswith("label that") and not rel.startswith("src/ui/"):
                        continue
                    if re.search(rx, bare):
                        problems.append(f"{rel}:{n}: {what} is a raw literal (use tr, or mark "
                                        f"`// {OK_MARK}`): {raw.strip()[:100]}")
                        break

    problems += check_languages(ids)

    for i in sorted(ids):
        if i not in used:
            problems.append(f"{EN.name}: {i}: unused")

    for p in problems:
        print(p)
    if NOTES and not a.quiet:
        print(f"note: {len(NOTES)} translation id(s) missing (English is used; translations on hold)")
    if not a.quiet:
        print(f"check_strings: {len(ids)} ids, {len(files)} source files, "
              f"{len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
