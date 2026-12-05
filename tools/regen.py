#!/usr/bin/env python3
"""Regenerate recompiled code from the disc and (re)configure the build.

    python tools/regen.py            # extract (if needed), analyze, recompile, configure
    python tools/regen.py --build    # ... and build ItinerantTale.exe

Steps:
  1. tools/extract_disc.py -> extracted/   (only if missing)
  2. ps1Analyzer  disc.bin  -> generated/vagrant_story_recomp.toml
  3. ps1Recomp    toml      -> generated/recompiled_out.cpp
  4. cmake configure build/game (picks up generated/recompiled_out.cpp)

The framework tools are built into build/tools on first use.  Extra analyzer
entry points (functions the prologue scan misses) live in
configs/extra_functions.txt, one hex address per line, '#' comments allowed.
"""
import argparse
import os
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(REPO, "ISO", "Vagrant Story (USA).bin")
GEN = os.path.join(REPO, "generated")
TOOLS = os.path.join(REPO, "build", "tools")
ANALYZER = os.path.join(TOOLS, "ps1Analyzer", "ps1Analyzer.exe")
RECOMP = os.path.join(TOOLS, "ps1Recomp", "ps1Recomp.exe")
EXTRA = os.path.join(REPO, "configs", "extra_functions.txt")
JOBS = str(os.cpu_count() or 8)


def run(cmd, log=None, **kw):
    print("+", " ".join(f'"{c}"' if " " in c else c for c in cmd))
    if log:
        with open(log, "w", encoding="utf-8", errors="replace") as f:
            r = subprocess.run(cmd, cwd=REPO, stdout=f, stderr=subprocess.STDOUT, **kw)
    else:
        r = subprocess.run(cmd, cwd=REPO, **kw)
    if r.returncode != 0:
        sys.exit(f"failed ({r.returncode}): {cmd[0]}" + (f" -- see {log}" if log else ""))


def extra_funcs():
    if not os.path.exists(EXTRA):
        return []
    out = []
    for line in open(EXTRA, encoding="utf-8"):
        line = line.split("#")[0].strip()
        if line:
            out += ["--add-func", line]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", action="store_true")
    a = ap.parse_args()

    if not os.path.exists(BIN):
        sys.exit(f"disc image not found: {BIN}")
    os.makedirs(GEN, exist_ok=True)

    if not os.path.exists(os.path.join(REPO, "extracted", "SLUS_010.40")):
        run([sys.executable, "-I", "tools/extract_disc.py", BIN, "extracted"])

    if not (os.path.exists(ANALYZER) and os.path.exists(RECOMP)):
        run(["cmake", "-S", "ps1recomp", "-B", TOOLS, "-G", "Ninja",
             "-DCMAKE_BUILD_TYPE=Release", "-DPS1RECOMP_BUILD_TESTS=OFF"])
        run(["cmake", "--build", TOOLS, "-j", JOBS, "--target", "ps1Analyzer", "ps1Recomp"])

    toml = os.path.join(GEN, "vagrant_story_recomp.toml")
    # Repo-relative paths: the analyzer records its input path in the toml,
    # which is tracked, so it must not contain machine-specific paths.
    rel = lambda p: os.path.relpath(p, REPO).replace(os.sep, "/")
    run([ANALYZER, rel(BIN), rel(toml)] + extra_funcs(),
        log=os.path.join(GEN, "analyzer.log"))
    run([RECOMP, rel(toml), "generated/recompiled_out.cpp"],
        log=os.path.join(GEN, "recomp.log"))

    run(["cmake", "-S", ".", "-B", os.path.join("build", "game"), "-G", "Ninja",
         "-DCMAKE_BUILD_TYPE=Release"], stdout=subprocess.DEVNULL)
    if a.build:
        run(["cmake", "--build", os.path.join("build", "game"), "-j", JOBS,
             "--target", "ps1Runtime"])
    print("regen done")


if __name__ == "__main__":
    main()
