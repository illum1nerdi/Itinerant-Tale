#!/usr/bin/env python3
"""Merge text-pack coverage files (PS1_TEXT_COVERAGE) against a pack.

    python -I tools/text_coverage.py game_assets/text_packs/test-all runs/*/cov/
    python -I tools/text_coverage.py PACK FILE_OR_FOLDER... [--unseen] [--out merged.txt]

A coverage file is what the runtime writes: one "<hook>[+<hook>] <id>" line
per pack string it swapped (appended as the run goes, since test runs end by
killing the game), and on a clean exit a sorted copy with "#" header lines and
"- <id>" lines for the strings never seen. A folder argument takes every
*.txt in it (PS1_TEXT_COVERAGE=<folder>/ gives one file per process).

Prints "<seen> of <total> pack strings seen", how many each hook swapped, and
seen/total per pack section (the id's first two fields, e.g.
BATTLE.PRG:statusStrings). Strings sharing one key count once, under the first
id the runtime keeps (files in path order), as the runtime does. No game text
is read or printed: only ids.
"""

import argparse
import collections
import os
import re
import sys

ENTRY = re.compile(r"^@(\S+)\s+fnv=([0-9a-fA-F]+)")


def pack_ids(pack):
    """The ids the runtime would track: translated entries, first id per key."""
    files = []
    for root, _, names in os.walk(pack):
        files += [os.path.join(root, n) for n in names if n.endswith(".txt")]
    ids, keys = [], set()
    for path in sorted(files):
        cur = None  # [id, key, text, original]
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
        for ln in lines + ["@"]:
            if ln.startswith("@"):
                if cur and cur[2] is not None and cur[2] != cur[3] and cur[1] not in keys:
                    keys.add(cur[1])
                    ids.append(cur[0])
                m = ENTRY.match(ln)
                cur = [m.group(1), m.group(2).lower(), None, None] if m else None
            elif cur and ln.startswith(">"):
                cur[2] = ln[1:] if cur[2] is None else cur[2] + "\n" + ln[1:]
            elif cur and ln.startswith("<"):
                cur[3] = ln[1:] if cur[3] is None else cur[3] + "\n" + ln[1:]
    return ids


def read_coverage(args):
    files = []
    for a in args:
        if os.path.isdir(a):
            files += [os.path.join(a, n) for n in sorted(os.listdir(a)) if n.endswith(".txt")]
        else:
            files.append(a)
    seen = collections.defaultdict(set)
    for f in files:
        for ln in open(f, encoding="utf-8", errors="replace"):
            ln = ln.strip()
            if not ln or ln.startswith("#") or ln.startswith("- "):
                continue
            via, _, sid = ln.partition(" ")
            if sid:
                seen[sid].update(via.split("+"))
    return files, seen


def section(sid):
    return ":".join(sid.split(":")[:2])


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n\n", 1)[1])
    ap.add_argument("pack")
    ap.add_argument("coverage", nargs="+")
    ap.add_argument("--unseen", action="store_true", help="list the ids never seen")
    ap.add_argument("--out", help="write the merged file (same format as the runtime's)")
    a = ap.parse_args()

    ids = pack_ids(a.pack)
    files, seen = read_coverage(a.coverage)
    if not ids:
        sys.exit(f"no translated entries in {a.pack}")
    idset = set(ids)
    hit = [i for i in ids if i in seen]
    stray = sorted(set(seen) - idset)
    print(f"text-pack coverage: {len(hit)} of {len(ids)} pack strings seen "
          f"({100.0 * len(hit) / len(ids):.1f}%), {len(files)} files")
    hooks = collections.Counter(h for i in hit for h in seen[i])
    print("by hook: " + ", ".join(f"{h} {n}" for h, n in sorted(hooks.items())))
    total = collections.Counter(section(i) for i in ids)
    got = collections.Counter(section(i) for i in hit)
    print("by section (seen/total):")
    for s in sorted(total):
        print(f"  {s:40} {got[s]:5} / {total[s]}")
    if stray:
        print(f"{len(stray)} ids in the coverage files are not in this pack (another pack?)")
    if a.unseen:
        print("not seen:")
        for i in ids:
            if i not in seen:
                print("  " + i)
    if a.out:
        with open(a.out, "w", encoding="utf-8", newline="\n") as o:
            o.write(f"# text-pack coverage: {len(hit)} seen, {len(ids) - len(hit)} not seen\n")
            for i in sorted(hit):
                o.write("+".join(sorted(seen[i])) + " " + i + "\n")
            o.write("# not seen\n")
            for i in sorted(set(ids) - set(hit)):
                o.write("- " + i + "\n")


if __name__ == "__main__":
    main()
