#!/usr/bin/env python3
"""Regression checkpoints: scripted smoke runs that must reach known points.

    python -I tools/regress.py                 # every checkpoint
    python -I tools/regress.py --build         # rebuild the runtime first
    python -I tools/regress.py first-fight-menu every-submenu
    python -I tools/regress.py --list

Checkpoints live in configs/regress.toml (format described there). Each runs
tools/smoke.py with a tag of regress-<name>; the verdict reads that run's
run.log and screenshots. Exit status 0 only if every selected checkpoint
passed. Runs are sequential: they share the CPU, and timing matters.
"""

import argparse
import glob
import os
import re
import subprocess
import sys
import time
import tomllib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONFIG = os.path.join(REPO, "configs", "regress.toml")

# Failures in any checkpoint.
GLOBAL_FORBID = [
    r"TIMED OUT",                                   # a script wait never met
    r"\[DISPATCH\] Unknown target",
    r"FATAL",
    r"\[Game\] (?:Exception|Unknown exception)",
    r"Assertion",
]


def load(path):
    with open(path, "rb") as f:
        cfg = tomllib.load(f)
    d = cfg.get("defaults", {})
    out = []
    for c in cfg.get("checkpoint", []):
        m = dict(d)
        m.update(c)
        m["env"] = list(d.get("env", [])) + list(c.get("env", []))
        out.append(m)
    return out


def display_lit(run_dir, tail=5):
    """Whether one of the last `tail` display screenshots (1500 VBlanks at the default 300) has anything on it
    (smoke.py's summary line `display non-black: n/m  first lit ... last lit:
    X`). Not just the very last: the opening cutscene fades to black between
    scenes, and its timing varies, so the final shot can land on a fade."""
    try:
        text = open(os.path.join(run_dir, "summary.txt"), encoding="utf-8").read()
    except OSError:
        return False
    m = re.search(r"display non-black: (\d+)/(\d+)(?:.*last lit: (\S+))?", text)
    if not m or m.group(1) == "0":
        return False
    shots = sorted(glob.glob(os.path.join(run_dir, "shots", "disp_*.png")))
    return bool(shots) and m.group(3) in [os.path.basename(s) for s in shots[-tail:]]


def script(cp):
    """The checkpoint's input script: `input`, then `repeat` expanded.

    repeat = { from = 61000, every = 1200, to = 100000, steps = "0:down/30,60:circle" }
    plays `steps` (VBlank offsets into the cycle) once per cycle from `from`
    up to `to`: a pattern too long to write out (moving about in a fight).
    """
    parts = [cp["input"]] if cp.get("input") else []
    rep = cp.get("repeat")
    if rep:
        steps = [s.strip() for s in rep["steps"].split(",") if s.strip()]
        for start in range(rep["from"], rep["to"], rep["every"]):
            for st in steps:
                off, rest = st.split(":", 1)
                parts.append(f"{start + int(off)}:{rest}")
    return ",".join(parts)


def run(cp, build):
    tag = "regress-" + cp["name"]
    cmd = [sys.executable, "-I", os.path.join(REPO, "tools", "smoke.py"),
           "-s", str(cp["seconds"]), "--speed", str(cp["speed"]),
           "--shots", str(cp.get("shots", 0)), "--tag", tag]
    if build:
        cmd.append("--build")
    if script(cp):
        cmd += ["--input", script(cp)]
    for kv in cp["env"]:
        cmd += ["--env", kv]
    started = time.time()
    subprocess.run(cmd, cwd=REPO, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    dirs = [d for d in glob.glob(os.path.join(REPO, "runs", "*-" + tag))
            if os.path.getmtime(d) >= started - 5]
    if not dirs:
        return None, ["smoke.py made no run directory"]
    run_dir = max(dirs, key=os.path.getmtime)
    try:
        log = open(os.path.join(run_dir, "run.log"), encoding="utf-8",
                   errors="replace").read()
    except OSError:
        return run_dir, ["no run.log"]
    problems = []
    for rx in cp.get("expect", []):
        if not re.search(rx, log):
            problems.append(f"missing: {rx}")
    # `allow`: lines that look like a failure but are intended (a wait used
    # only to repeat a press until it times out).
    allowed = [re.compile(rx) for rx in cp.get("allow", [])]
    lines = [l for l in log.splitlines() if not any(a.search(l) for a in allowed)]
    for rx in GLOBAL_FORBID + list(cp.get("forbid", [])):
        r = re.compile(rx)
        hit = next((l for l in lines if r.search(l)), None)
        if hit:
            problems.append(f"found: {hit[:120]}")
    if cp.get("lit") and not display_lit(run_dir):
        problems.append("last display frames are black")
    return run_dir, problems


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("names", nargs="*", help="checkpoints to run (default: all)")
    ap.add_argument("--build", action="store_true", help="rebuild the runtime first")
    ap.add_argument("--list", action="store_true", help="list the checkpoints")
    ap.add_argument("--config", default=CONFIG, help="checkpoint file (default: %(default)s)")
    a = ap.parse_args()
    cps = load(a.config)
    if a.list:
        for c in cps:
            print(f"{c['name']:<22} {c['seconds']:>4}s  {c.get('input', '')[:70]}")
        return 0
    if a.names:
        unknown = set(a.names) - {c["name"] for c in cps}
        if unknown:
            print("unknown checkpoint(s): " + ", ".join(sorted(unknown)))
            return 2
        cps = [c for c in cps if c["name"] in a.names]
    if a.build:
        # Build once, up front. A failed build must stop the run: otherwise
        # every checkpoint quietly tests the previous executable (on Windows
        # the link also fails while another game instance holds the exe).
        r = subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "smoke.py"),
                            "--build-only"], cwd=REPO)
        if r.returncode != 0:
            print("build failed; no checkpoints run")
            return 1
    results = []
    for i, cp in enumerate(cps):
        print(f"[{i + 1}/{len(cps)}] {cp['name']} ({cp['seconds']} s) ...", flush=True)
        run_dir, problems = run(cp, False)
        results.append((cp["name"], run_dir, problems))
        print(("  PASS" if not problems else "  FAIL") +
              (f"  {os.path.relpath(run_dir, REPO)}" if run_dir else ""), flush=True)
        for p in problems:
            print("    " + p)
    failed = [r for r in results if r[2]]
    print(f"\n{len(results) - len(failed)}/{len(results)} checkpoints passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
