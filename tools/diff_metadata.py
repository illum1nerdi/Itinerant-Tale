#!/usr/bin/env python3
"""Diff two interpreter metadata TOMLs, table by table, on what the interpreter reads.

    python -I tools/diff_metadata.py OLD.toml NEW.toml
    python -I tools/diff_metadata.py --old-git HEAD [NEW.toml]   # OLD = the tracked copy at a git rev

Compares the tables Interpreter::loadMetadata reads (and the fields it reads from
each), keeping file order only within one address (a later [[hle_functions]] at the
same address wins; entry hooks at one address run in file order). Tables the interpreter never
reads ([[functions]], [[local_jumps]], [[skips]], ...) are listed but not compared.
Overlay binary_path values are resolved against each file's directory, so the same
file reached by another relative path still compares equal. Exit status 1 on a
difference.
"""
import argparse
import os
import subprocess
import sys
import tomllib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT = os.path.join(REPO, "generated", "vagrant_story_recomp.toml")

# table -> fields the interpreter reads (interpreter.cpp loadMetadata). `hle_functions`
# only counts when hle is true; an entry that is off does nothing, so it is not compared.
READ = {
    "hle_functions": ("name", "address"),
    "entry_hooks": ("name", "address", "module"),
    "idle_loops": ("address",),
    "pump_only": ("address",),
    "patches": ("address", "expected", "replacement", "flag"),
    "stubs": ("address",),
    "overlays": ("name", "ram_base", "binary_path"),
}


def addr(v):
    return int(v, 16) if isinstance(v, str) else v


def rows(doc, base_dir, table):
    out = []
    for x in doc.get(table, []):
        if table == "hle_functions" and not x.get("hle"):
            continue
        row = []
        for k in READ[table]:
            v = x.get(k)
            if k == "binary_path" and v is not None:
                v = os.path.normpath(os.path.join(base_dir, v))
            elif k in ("address", "expected", "replacement", "ram_base") and v is not None:
                v = addr(v)
            row.append(v)
        out.append(tuple(row))
    # Only the order within one address (or overlay name) can matter: a later
    # [[hle_functions]] at the same address wins, hooks at one address run in file
    # order. A stable sort drops the rest of the file order.
    key = 0 if table == "overlays" else READ[table].index("address")
    return sorted(out, key=lambda r: r[key])


def load(path_or_text, base_dir, text=False):
    doc = tomllib.loads(path_or_text) if text else tomllib.load(open(path_or_text, "rb"))
    return doc


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("old", nargs="?")
    ap.add_argument("new", nargs="?", default=DEFAULT)
    ap.add_argument("--old-git", metavar="REV",
                    help="take OLD from `git show REV:generated/vagrant_story_recomp.toml`")
    a = ap.parse_args()
    if a.old_git:
        if a.old and a.new == DEFAULT:
            a.new = a.old
        txt = subprocess.run(["git", "show", f"{a.old_git}:generated/vagrant_story_recomp.toml"],
                             cwd=REPO, capture_output=True, text=True, check=True).stdout
        old, old_dir = tomllib.loads(txt), os.path.dirname(DEFAULT)
    elif a.old:
        old, old_dir = load(a.old, None), os.path.dirname(os.path.abspath(a.old))
    else:
        ap.error("give OLD or --old-git")
    new, new_dir = load(a.new, None), os.path.dirname(os.path.abspath(a.new))

    bad = 0
    for t in READ:
        o, n = rows(old, old_dir, t), rows(new, new_dir, t)
        if o == n:
            print(f"  same  {t}: {len(o)}")
            continue
        bad += 1
        print(f"  DIFF  {t}: old {len(o)}, new {len(n)}")
        so, sn = set(o), set(n)
        for r in [r for r in o if r not in sn][:10]:
            print(f"        - {r}")
        for r in [r for r in n if r not in so][:10]:
            print(f"        + {r}")
        if so == sn:
            print("        (same rows, different order or multiplicity)")
    for t in sorted((set(old) | set(new)) - set(READ)):
        print(f"  (not read by the interpreter) {t}: old {len(old.get(t, [])) if isinstance(old.get(t), list) else int(t in old)}, "
              f"new {len(new.get(t, [])) if isinstance(new.get(t), list) else int(t in new)}")
    print("metadata tables the interpreter reads: " + ("DIFFER" if bad else "identical"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
