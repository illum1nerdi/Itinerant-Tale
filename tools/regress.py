#!/usr/bin/env python3
"""Regression checkpoints: scripted smoke runs that must reach known points.

    python -I tools/regress.py                 # every checkpoint
    python -I tools/regress.py --build         # rebuild the runtime first
    python -I tools/regress.py first-fight-menu every-submenu
    python -I tools/regress.py --list
    python -I tools/regress.py --cpu interp    # the same (interp is the only CPU)

Checkpoints live in configs/regress.toml (format described there). A
checkpoint with `from_save = "<fixture>"` starts from a memory-card save made
at the first fight instead of replaying the opening; the card is made on first
use (and again if it fails to load) under game_assets/test_fixtures/, which is
ignored and guarded like every other game save. `--make-fixtures` remakes them
all. Each runs
tools/smoke.py with a tag of regress-<name>; the verdict reads that run's
run.log and screenshots. A checkpoint ends as soon as all its `expect` regexes match (smoke.py
--stop-when); `run_full = true` in it keeps the whole window. Exit status 0 only if every selected checkpoint
passed. Runs go in parallel (-j N); fixtures are made first, one at a time, and
a checkpoint that continues from another's cards or settings waits for it. A
checkpoint that is timing-sensitive under load sets `serial = true` and runs
alone after the parallel batch.

A from_save checkpoint starts from a save state (PS1_STATE_LOAD) instead of
walking the title and LOAD screens: a state is made on the interpreter from
each fixture's card right after "Game loaded." and cached under
game_assets/test_fixtures/states, keyed by the exe, card and load script (an
unchanged build reuses it across runs). Different builds (worktrees) coexist
there: nothing is deleted because another build made a state; only entries
unused for 12 h are pruned (and oldest-first beyond a 2 GB cap, never anything
touched within the last hour). A state is written atomically (os.replace); each checkpoint loads it at the first
VBlank. The card is still copied in. Checkpoints with their own
`load` or a `from_card` (they test loading) keep the card path, as does
--no-state; a checkpoint failing from a state is retried from the card and
reported as "PASS (card fallback)" (listed after the totals; --strict-state
makes those fail).
"""

import argparse
import concurrent.futures
import glob
import os
import re
import shutil
import subprocess
import sys
import time
import threading

if sys.version_info < (3, 11):
    sys.exit("regress.py needs Python 3.11+ (tomllib); Ubuntu 22.04: sudo apt install python3.11")
import tomllib

T_START = time.time()
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONFIG = os.path.join(REPO, "configs", "regress.toml")
FIXTURES = os.path.join(REPO, "game_assets", "test_fixtures")
# What the card holds after a save: the directory entry of VS's save file.
SAVE_MARK = re.compile(rb"B[AEI]S[A-Z]{3}[-P]\d{5}VAG")  # any VS save file (VAG1..5), any release (JP: BISLPSP02377)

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


def load_fixtures(path):
    with open(path, "rb") as f:
        return tomllib.load(f).get("fixture", {})


def fixture_path(name):
    return os.path.join(FIXTURES, name + ".mcd")


def make_fixture(name, fx, fixtures=None):
    """Play the fixture's script from boot (or, with `from_save`, from another
    fixture's save) and keep the card it saved to slot 1.

    Returns an error string, or None once game_assets/test_fixtures/<name>.mcd exists."""
    print(f"  making fixture '{name}' ({fx['seconds']} s) ...", flush=True)
    cp = dict(fx, name="fixture-" + name)
    cp["env"] = list(fx.get("env", []))
    if fx.get("from_save"):
        # The base fixture's load script goes first; this fixture's own `load`
        # is for the checkpoints that start from it.
        cp["load"] = fixtures[fx["from_save"]]["load"]
    run_dir, problems = run(cp, False, fixtures)
    if not run_dir:
        return "fixture run made no run directory"
    card = os.path.join(run_dir, "memcards", "card1.mcd")
    try:
        data = open(card, "rb").read()
    except OSError:
        return "fixture run left no card1.mcd"
    if not SAVE_MARK.search(data) or (fx.get("from_save") and
                                 data == open(fixture_path(fx["from_save"]), "rb").read()):
        return f"fixture run saved nothing ({os.path.relpath(run_dir, REPO)})"
    if problems:
        return "fixture run failed: " + "; ".join(problems)
    os.makedirs(FIXTURES, exist_ok=True)
    # Written aside and renamed into place: a remake (after a failure) happens
    # while other checkpoints may be starting and copying the card, and they
    # must get the old card or the new one, never half of one.
    tmp = fixture_path(name) + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, fixture_path(name))
    return None


def lit_problem(run_dir, tail=5):
    """None if one of the last `tail` display screenshots (1500 VBlanks at the default 300) has anything on it
    (smoke.py's summary line `display non-black: n/m  first lit ... last lit:
    X`). Not just the very last: the opening cutscene fades to black between
    scenes, and its timing varies, so the final shot can land on a fade.
    Otherwise, why not: the problem string for the verdict."""
    try:
        text = open(os.path.join(run_dir, "summary.txt"), encoding="utf-8").read()
    except OSError:
        return "lit: no summary.txt (smoke.py failed to write its report)"
    m = re.search(r"display non-black: (\d+)/(\d+)(?:.*last lit: (\S+))?", text)
    if not m:
        return "lit: no display shots"
    if m.group(1) == "0":
        return f"lit: all {m.group(2)} display shots are black"
    shots = sorted(glob.glob(os.path.join(run_dir, "shots", "disp_*.png")))
    if not shots or m.group(3) not in [os.path.basename(s) for s in shots[-tail:]]:
        return (f"lit: last {tail} display shots are black (last lit: {m.group(3)}, "
                f"last shot: {os.path.basename(shots[-1]) if shots else 'none'})")
    return None


def script(cp):
    """The checkpoint's input script: `input`, then `repeat` expanded, then `after`.

    repeat = { from = 61000, every = 1200, to = 100000, steps = "0:down/30,60:circle" }
    plays `steps` (VBlank offsets into the cycle) once per cycle from `from`
    up to `to`: a pattern too long to write out (moving about in a fight).
    `after` usually starts with an `until:` step, which ends the repeat early
    once the game reaches a known state (runtime/input/input_script.h).
    """
    parts = [cp["input"]] if cp.get("input") else []
    rep = cp.get("repeat")
    if rep and rep.get("cycles"):
        # repeat = { cycles = N, every = 1200, steps = "..." } (no `from`):
        # the cycles follow the previous step (a wait, say) with `+N` offsets,
        # so the pattern starts from a game state, not a VBlank.
        steps = [s.strip() for s in rep["steps"].split(",") if s.strip()]
        offs = [(int(s.split(":", 1)[0]), s.split(":", 1)[1]) for s in steps]
        at = 0  # where the previous step is, as an offset into the cycle
        for c in range(rep["cycles"]):
            for off, rest in offs:
                parts.append(f"+{c * rep['every'] + off - at}:{rest}")
                at = c * rep["every"] + off
    elif rep:
        steps = [s.strip() for s in rep["steps"].split(",") if s.strip()]
        for start in range(rep["from"], rep["to"], rep["every"]):
            for st in steps:
                off, rest = st.split(":", 1)
                parts.append(f"{start + int(off)}:{rest}")
    if cp.get("after"):
        parts.append(cp["after"])
    return ",".join(parts)


def wants_state(cp):
    """Whether this checkpoint may start from the fixture's save state instead
    of playing the fixture's load script (the interpreter is the CPU under
    test; a state load hands any recompiled run over to it), not for one that tests loading
    from the card (its own `load`, or `from_card`), nor one using states."""
    return bool(cp.get("from_save") and not NO_STATE and not cp.get("load") and not cp.get("no_state")
                and not cp.get("from_card")
                and not any(kv.startswith(("PS1_STATE_", "PS1_WARP=")) for kv in cp["env"]))


def state_name(cp):
    """The key of the state a checkpoint starts from: its fixture, or (with a
    `state_load` script, e.g. one that stops in a cinematic) the fixture plus
    that script."""
    import hashlib
    if cp.get("state_load"):
        return cp["from_save"] + "@" + hashlib.sha1(cp["state_load"].encode()).hexdigest()[:6]
    return cp["from_save"]


def state_ok(cp):
    return wants_state(cp) and state_name(cp) in STATES and state_name(cp) not in STATE_BAD


def state_key(fx, fixtures, load):
    """What a state depends on: the executable (a state loads only into the
    build that made it), the fixture's card and its load script."""
    import hashlib
    h = hashlib.sha1()
    for path in (os.path.join(REPO, "build", "game", "ps1recomp", "ps1Runtime", "ItinerantTale.exe" if os.name == "nt" else "ItinerantTale"), fixture_path(fx)):
        with open(path, "rb") as f:
            h.update(hashlib.sha1(f.read()).digest())
    h.update(load.encode())
    return h.hexdigest()[:16]


STATE_MAX_AGE_H = 12.0   # states untouched this long are pruned
STATE_CACHE_CAP = 2 << 30  # total bytes; oldest go first beyond this
STATE_PROTECT_S = 3600   # never prune anything touched within the last hour


def prune_states(cache, now=None, max_age_h=None, cap=None, protect_s=None):
    """Prune the shared states cache by age and size. States are keyed by build
    (the exe hash is in the file name), so builds living side by side in
    different worktrees never delete each other's: only entries not used for
    max_age_h are removed, then oldest-first while over cap, and anything
    touched within protect_s (possibly in use right now) is always kept.
    Returns the removed paths."""
    now = time.time() if now is None else now
    max_age_h = STATE_MAX_AGE_H if max_age_h is None else max_age_h
    cap = STATE_CACHE_CAP if cap is None else cap
    protect_s = STATE_PROTECT_S if protect_s is None else protect_s
    ents = []
    for f in glob.glob(os.path.join(cache, "*.state")):
        try:
            st = os.stat(f)
        except OSError:
            continue
        ents.append([st.st_mtime, st.st_size, f])
    ents.sort()
    removed = []
    total = sum(e[1] for e in ents)
    for mt, sz, f in ents:
        age = now - mt
        if age < protect_s:
            continue
        if age > max_age_h * 3600 or total > cap:
            try:
                os.remove(f)
                removed.append(f)
                total -= sz
            except OSError:
                pass  # in use by another process
    return removed


def make_state(name, fx, fixtures, load):
    """Play the fixture's load script (or `load`) on the interpreter and save a
    state of the loaded field to a file kept for this run. Returns an error or None."""
    cache = os.path.join(FIXTURES, "states")
    os.makedirs(cache, exist_ok=True)
    key = state_key(fx, fixtures, load)
    dst = os.path.join(cache, f"{name}-{key}.state")
    if os.path.exists(dst):
        # An unchanged build, card and load script: reuse the state.
        STATES[name] = dst
        try:
            os.utime(dst)  # LRU: a reused state is fresh
        except OSError:
            pass
        print(f"  save state '{name}' reused ({key})", flush=True)
        return None
    prune_states(cache)  # old entries only; never another live build's
    d = os.path.join(REPO, "runs", f"_states-{os.getpid()}")
    os.makedirs(d, exist_ok=True)
    cp = {"name": "state-" + name.replace("@", "-"), "seconds": 60, "speed": "8", "shots": 0,
          "from_save": fx, "load": load, "input": "+30:state_save",
          "env": ["PS1_STATE_DIR=" + d, "PS1_STATE_CONFIRM=0",
                  "PS1_SAVE_LIST=classic"],
          "expect": [r"\[state\] saved "]}
    print(f"  making save state '{name}' ...", flush=True)
    t0 = time.time()
    run_dir, problems = run(cp, False, fixtures, make=True)
    files = glob.glob(os.path.join(d, "*.state"))
    if problems or not files:
        return "; ".join(problems) or "no state file written"
    os.replace(files[0], dst)
    STATES[name] = dst
    print(f"  save state '{name}' ready ({time.time() - t0:.0f} s)", flush=True)
    return None


def latest_report(run_dir):
    """The newest bug_reports/<stamp> folder of a run, or None."""
    dirs = glob.glob(os.path.join(run_dir or "", "bug_reports", "*", "state.csv")) if run_dir else []
    return os.path.dirname(max(dirs, key=os.path.getmtime)) if dirs else None


def state_rows(report):
    """A report's state.csv rows (without the header), as lists of strings."""
    try:
        lines = open(os.path.join(report, "state.csv"), encoding="utf-8").read().splitlines()
    except OSError:
        return []
    return [l.split(",") for l in lines[1:] if l]


def compare_reports(report, run_dir, at, tol):
    """The replay's own report, taken at VBlank `at`, has Ashley (x, y, z) within
    `tol` of the original's (state.csv columns 10..12). Prints both."""
    mine = latest_report(run_dir)
    if not mine:
        return ["the replay wrote no bug report"]
    def row(rep):
        return next((r for r in state_rows(rep) if int(r[0]) == at), None)
    a, b = row(report), row(mine)
    if not a or not b or not a[10] or not b[10]:
        return [f"no position at VBlank {at} in both reports"]
    pa, pb = [int(v) for v in a[10:13]], [int(v) for v in b[10:13]]
    d = max(abs(x - y) for x, y in zip(pa, pb))
    print(f"  [replay] VBlank {at}: original x,y,z = {pa}, replay = {pb} (max difference {d}, "
          f"tolerance {tol})", flush=True)
    if d > tol:
        return [f"replay position {pb} differs from the report's {pa} by {d} (> {tol})"]
    return []


REPLAY_AT = {}  # checkpoint name -> (report folder, VBlank) of a from_report replay


def run(cp, build, fixtures, make=False):
    """One smoke run. With `from_save`, its card is copied in and the
    fixture's `load` script runs first (`fixtures`: the [fixture] tables)."""
    tag = "regress-" + cp["name"]
    cmd = [sys.executable, "-I", os.path.join(REPO, "tools", "smoke.py"),
           "-s", str(cp["seconds"]), "--speed", str(cp["speed"]),
           "--shots", str(cp.get("shots", 0)), "--tag", tag]
    if build:
        cmd.append("--build")
    steps = script(cp)
    env = list(cp["env"]) + EXTRA_ENV
    use_state = not make and state_ok(cp)
    USED_STATE[cp["name"]] = use_state
    if cp.get("from_save"):
        load_steps = cp.get("load") or fixtures[cp["from_save"]]["load"]
        if use_state:
            # Start from the state of the loaded field: no title/LOAD walk
            # (the card is still copied in, for checkpoints that save).
            # The script starts at VBlank 1, before the state is applied: wait
            # for the field's control mode (0 at boot) so its waits see the state
            # (`state_wait`: another wait that is false at boot, for a state
            # made by a `state_load` script that stops elsewhere).
            load_steps = cp.get("state_wait", "wait:0x800F196C=1/600")
            env.append("PS1_STATE_LOAD=" + STATES[state_name(cp)])
            env.append("PS1_STATE_CONFIRM=0")
        if "PS1_CONFIRM=modern" in env:
            # The fixture's load script presses the game's own confirm
            # (circle); with the modern layout that button is cross.
            load_steps = re.sub(r"\b(circle|cross)\b",
                                lambda m: "cross" if m.group(1) == "circle" else "circle",
                                load_steps)
        steps = ",".join(p for p in (load_steps, steps) if p)
        cmd += ["--card", fixture_path(cp["from_save"])]
        src = RUN_DIRS.get(cp.get("from_card"))
        if src:
            # The cards a previous checkpoint left behind replace the fixture's.
            for flag, name in (("--card", "card1.mcd"), ("--card2", "card2.mcd")):
                card = os.path.join(src, "memcards", name)
                if os.path.exists(card):
                    if flag in cmd:
                        cmd[cmd.index(flag) + 1] = card
                    else:
                        cmd += [flag, card]
            # The 50-slot save list's other card files (card3..card10.mcd).
            for n in range(3, 11):
                card = os.path.join(src, "memcards", f"card{n}.mcd")
                if os.path.exists(card):
                    cmd += ["--extra-card", card]
            # The Modern chest's second halves, beside their cards
            # (card<n>.mcd.chest-<key>).
            for card in sorted(glob.glob(os.path.join(src, "memcards", "card*.mcd.chest-*"))):
                if not card.endswith(".tmp"):
                    cmd += ["--extra-card", card]
            # The Snowfly Forest map's exits-taken record (forest_map.txt).
            record = os.path.join(src, "memcards", "forest_map.txt")
            if os.path.exists(record):
                cmd += ["--extra-card", record]
        # The default Cross taps would cancel the LOAD screens.
        env = [kv for kv in env if not kv.startswith("PS1_AUTO_CROSS=")]
    report = None
    if cp.get("from_report"):
        # Replay a bug report another checkpoint took: its start.state, its
        # inputs.txt and a `report` at the same VBlank (compare_reports).
        report = latest_report(RUN_DIRS.get(cp["from_report"]))
        if not report:
            return None, [f"no bug report from '{cp['from_report']}'"]
        rows = state_rows(report)
        if not rows:
            return None, ["the report has no state.csv rows"]
        at = int(rows[-1][0])
        text = open(os.path.join(report, "inputs.txt"), encoding="utf-8").read().strip()
        steps = ",".join(p for p in (text, f"{at}:report", steps) if p)
        env += ["PS1_STATE_LOAD=" + os.path.join(report, "start.state"),
                "PS1_REPLAY_CLOCK=1", "PS1_STATE_CONFIRM=0", "PS1_REPORT_STATE_EVERY=0"]
        cmd += ["--card", os.path.join(report, "card1.mcd")]
        REPLAY_AT[cp["name"]] = (report, at)
    if cp.get("from_settings"):
        # The settings.toml another checkpoint's run left (its menus' choices),
        # copied, so this run reads what that one saved without changing it.
        src = RUN_DIRS.get(cp["from_settings"])
        settings = os.path.join(src, "settings.toml") if src else None
        if not settings or not os.path.exists(settings):
            return None, [f"no settings.toml from '{cp['from_settings']}'"]
        os.makedirs(os.path.join(REPO, "runs"), exist_ok=True)
        copy = os.path.join(REPO, "runs", f"_settings-{tag}.toml")
        shutil.copyfile(settings, copy)
        env.append("PS1_SETTINGS=" + copy)
    if steps:
        if len(steps) > 8000:
            # Too long for a command line or an environment variable: hand it
            # over as a file (`@path`, read by the runtime).
            os.makedirs(os.path.join(REPO, "runs"), exist_ok=True)
            path = os.path.join(REPO, "runs", f"_script-{tag}.txt")
            with open(path, "w") as f:
                f.write(steps)
            steps = "@" + path
        cmd += ["--input", steps]
    if not cp.get("run_full"):
        for rx in cp.get("expect", []):
            cmd += ["--stop-when", rx]
    for kv in env:
        cmd += ["--env", kv]
    started = time.time()
    proc = subprocess.run(cmd, cwd=REPO, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    out = proc.stdout.decode("utf-8", "replace")
    dirs = [d for d in glob.glob(os.path.join(REPO, "runs", "*-" + tag))
            if os.path.getmtime(d) >= started - 5]
    if not dirs:
        return None, ["smoke.py made no run directory"]
    run_dir = max(dirs, key=os.path.getmtime)
    if not os.path.exists(os.path.join(run_dir, "summary.txt")):
        # smoke.py died before its report: keep what it printed (a traceback).
        with open(os.path.join(run_dir, "smoke-output.txt"), "w", encoding="utf-8") as f:
            f.write(out)
    try:
        EARLY[run_dir] = "stopped early" in open(
            os.path.join(run_dir, "summary.txt"), encoding="utf-8").read(3000)
    except OSError:
        pass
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
    # `card_saved = ["card1.mcd"]`: the run left a save on that card, and it
    # differs from the one the run started with (the fixture's, or from_card's).
    for name in cp.get("card_saved", []):
        after = os.path.join(run_dir, "memcards", name)
        before = None
        if cp.get("from_card") and RUN_DIRS.get(cp["from_card"]):
            before = os.path.join(RUN_DIRS[cp["from_card"]], "memcards", name)
        elif cp.get("from_save") and name == "card1.mcd":
            before = fixture_path(cp["from_save"])
        try:
            data = open(after, "rb").read()
        except OSError:
            problems.append(f"no {name} in the run")
            continue
        if not SAVE_MARK.search(data):
            problems.append(f"{name} holds no save")
        elif before and os.path.exists(before) and open(before, "rb").read() == data:
            problems.append(f"{name} is unchanged: nothing was written")
    if report:
        problems += compare_reports(report, run_dir, REPLAY_AT[cp["name"]][1],
                                    cp.get("tolerance", 16))
    if cp.get("lit"):
        why = lit_problem(run_dir)
        if why:
            problems.append(why)
    if not os.path.exists(os.path.join(run_dir, "summary.txt")):
        last = [l for l in out.splitlines() if l.strip()]
        problems.append("smoke.py wrote no summary.txt"
                        + (f": {last[-1][:120]}" if last else ""))
    for chk in cp.get("pixels", []):
        problems += check_pixels(run_dir, log, chk)
    for chk in cp.get("pages", []):
        problems += check_pages(run_dir, chk)
    for chk in cp.get("holes", []):
        problems += check_holes(run_dir, chk)
    for chk in cp.get("snow", []):
        problems += check_snow(run_dir, chk)
    for chk in cp.get("pgxp", []):
        problems += check_pgxp(run_dir, log, chk)
    if cp.get("latency"):
        problems += check_latency(log, cp["latency"])
    if cp.get("framecap"):
        problems += check_framecap(log, cp["framecap"])
    if problems and not EARLY.get(run_dir) and not cp.get("run_full"):
        # Never got to its expects: say where the script got stuck.
        stuck = [l for l in lines  # less the `allow`ed lines
                 if l.startswith("[script] vsync=") and l.endswith("TIMED OUT")]
        if stuck:
            # First, for the summary line (and not again as a forbid hit).
            problems = ["stuck at: " + stuck[0][:120]] + [
                p for p in problems if p != "found: " + stuck[0][:120]]
    return run_dir, problems


def script_vsync(log, rx):
    """The VBlank of the first `[script] vsync=N ...` line whose rest matches `rx`."""
    r = re.compile(rx)
    for m in re.finditer(r"\[script\] vsync=(\d+) (.*)", log):
        if r.search(m.group(2)):
            return int(m.group(1))
    return None


def check_latency(log, lim):
    """A `latency` check (PS1_LATENCY=1, display paced): every
    `[latency] paced: ... p50 X, p95 Y, max Z` line (one per 10 s) must be
    within `p50_max` / `p95_max` / `max_max` ms, and there must be at least
    `min_lines` of them. A frame queued behind the one on screen adds a whole
    refresh to every number, so a loose bound still catches it."""
    rows = re.findall(r"\[latency\] paced:.*?p50 ([\d.]+), p95 ([\d.]+), max ([\d.]+)", log)
    problems = []
    if len(rows) < lim.get("min_lines", 1):
        problems.append(f"latency: {len(rows)} paced report(s), wanted {lim.get('min_lines', 1)}")
    for n, (p50, p95, mx) in enumerate(rows, 1):
        for name, val in (("p50", p50), ("p95", p95), ("max", mx)):
            bound = lim.get(name + "_max")
            if bound is not None and float(val) > bound:
                problems.append(f"latency report {n}: {name} {val} ms > {bound} ms")
    return problems


def check_framecap(log, lim):
    """A `framecap` check (PS1_FRAME_CAP, fast forward held so the guest offers
    more pictures than the cap): every `[framecap] 10 s: cap C Hz, N presents
    (R Hz measured), guest M VBlanks (G Hz)` line (one per 10 s) must show
    R <= C * (1 + tol), and where the guest offered at least C * 1.15 (a
    saturated window) R >= C * (1 - tol): the present rate sits on the cap.
    `skip_first` drops the first window, `floor_tolerance` is the floor's own
    tolerance (default `tolerance`). `floor = false` checks the ceiling only (a cap above what the host can
    present). `cap` pins C (the limiter's effective cap, i.e. the display clamp did not
    lower it), `min_saturated` is how many saturated windows are required."""
    tol = lim.get("tolerance", 0.05)  # the ceiling
    ftol = lim.get("floor_tolerance", tol)  # the floor
    rows = re.findall(r"\[framecap\] 10 s: cap (\d+) Hz, \d+ presents \(([\d.]+) Hz measured\), "
                      r"guest \d+ VBlanks \(([\d.]+) Hz\)", log)
    problems = []
    if len(rows) < lim.get("min_lines", 1):
        problems.append(f"framecap: {len(rows)} report(s), wanted {lim.get('min_lines', 1)}")
    saturated = 0
    if lim.get("skip_first"):  # the first window includes the run-up to fast forward
        rows = rows[1:]
    for n, (cap, rate, guest) in enumerate(rows, 1):
        cap, rate, guest = float(cap), float(rate), float(guest)
        if "cap" in lim and cap != lim["cap"]:
            problems.append(f"framecap report {n}: cap {cap:.0f} Hz, wanted {lim['cap']}")
        if rate > cap * (1 + tol):
            problems.append(f"framecap report {n}: {rate} Hz presented > cap {cap:.0f} Hz")
        if guest >= cap * 1.15:
            saturated += 1
            if lim.get("floor", True) and rate < cap * (1 - ftol):
                problems.append(f"framecap report {n}: {rate} Hz presented < cap {cap:.0f} Hz "
                                f"with the guest at {guest} Hz")
    if saturated < lim.get("min_saturated", 0):
        problems.append(f"framecap: {saturated} window(s) with the guest over the cap, wanted "
                        f"{lim.get('min_saturated')}")
    return problems


def check_pixels(run_dir, log, chk):
    """A `pixels` check: in every display shot from the `from` script line's
    VBlank (+ `from_offset`) to the `to` one's (+ `to_offset`), the number of
    pixels inside `box` = [x0, y0, x1, y1] (display pixels, x1/y1 exclusive)
    whose colour lies within `rgb_min`..`rgb_max` is at least `min` and at
    most `max`. `from`/`to` are regexes on the rest of a `[script] vsync=N`
    line (e.g. 'map button'). Needs `shots` > 0. `image = "hires"` checks the
    N x / widescreen pictures (hires_*.png) instead; `min_width`/`max_width`
    bound each shot's width (a 4:3 screen in widescreen has no wide picture)
    and `allow_none` passes a range without shots; `green_over_red = d` also
    needs g >= r + d (a green tint over any background). Returns problem
    strings."""
    name = chk.get("name", "pixels")
    lo, hi = script_vsync(log, chk["from"]), script_vsync(log, chk["to"])
    if lo is None or hi is None:
        return [f"{name}: no script line for from/to"]
    lo += chk.get("from_offset", 0)
    hi += chk.get("to_offset", 0)
    shots = []
    kind = chk.get("image", "disp")
    for path in sorted(glob.glob(os.path.join(run_dir, "shots", kind + "_*.png"))):
        m = re.match(kind + r"_(\d+)\.png$", os.path.basename(path))
        if m and lo <= int(m.group(1)) <= hi:
            shots.append(path)
    if not shots and not chk.get("allow_none"):
        return [f"{name}: no display shots in VBlanks {lo}..{hi}"]
    try:
        from PIL import Image
    except ImportError:
        return [f"{name}: Pillow is not installed (pip install pillow)"]
    rmin, rmax = chk.get("rgb_min", [0, 0, 0]), chk.get("rgb_max", [255, 255, 255])
    problems = []
    for path in shots:
        img = Image.open(path).convert("RGB")
        if not chk.get("min_width", 0) <= img.width <= chk.get("max_width", 1 << 30):
            problems.append(f"{name}: {os.path.basename(path)} is {img.width} wide "
                            f"(want {chk.get('min_width', 0)}..{chk.get('max_width', 'any')})")
            continue
        x0, y0, x1, y1 = chk.get("box", [0, 0, img.width, img.height])
        crop = img.crop((x0, y0, min(x1, img.width), min(y1, img.height)))
        pixels = (crop.get_flattened_data() if hasattr(crop, "get_flattened_data")
                  else crop.getdata())
        n = 0
        gor = chk.get("green_over_red")
        for r, g, b in pixels:
            if (rmin[0] <= r <= rmax[0] and rmin[1] <= g <= rmax[1]
                    and rmin[2] <= b <= rmax[2] and (gor is None or g >= r + gor)):
                n += 1
        if n < chk.get("min", 0) or n > chk.get("max", 1 << 30):
            problems.append(f"{name}: {n} matching pixels in {os.path.basename(path)} "
                            f"(want {chk.get('min', 0)}..{chk.get('max', 'any')})")
    return problems


def check_pages(run_dir, chk):
    """A `pages` check (widened black pages, docs/notes/widescreen-cutscenes.md
    D2): a shot whose 4:3 picture (disp_N.png) is at least `black` (default 85)
    percent pure black is a credits or text page; its widened picture
    (hires_N.png) must then be black outside the centre 4:3: at most `max_lit`
    pixels brighter than `lit` (default 24) in the side margins (the columns
    left of x = (width - 320) / 2 and right of x = (width + 320) / 2). At least
    `min_pages` such shots must exist, so a run that never reaches a page fails."""
    name = chk.get("name", "pages")
    try:
        from PIL import Image
    except ImportError:
        return [f"{name}: Pillow is not installed (pip install pillow)"]
    pages, problems = 0, []
    for path in sorted(glob.glob(os.path.join(run_dir, "shots", "hires_*.png"))):
        m = re.match(r"hires_(\d+)\.png$", os.path.basename(path))
        disp = os.path.join(run_dir, "shots", f"disp_{m.group(1)}.png") if m else None
        if not disp or not os.path.exists(disp):
            continue
        d = Image.open(disp).convert("RGB")
        dp = d.get_flattened_data() if hasattr(d, "get_flattened_data") else d.getdata()
        if 100 * sum(1 for px in dp if px == (0, 0, 0)) < chk.get("black", 85) * d.width * d.height:
            continue
        img = Image.open(path).convert("RGB")
        if img.width <= 320:
            continue
        pages += 1
        m0 = (img.width - 320) // 2
        lit = chk.get("lit", 24)
        lit_n = 0
        for box in ((0, 0, m0, img.height), (img.width - m0, 0, img.width, img.height)):
            crop = img.crop(box)
            px = crop.get_flattened_data() if hasattr(crop, "get_flattened_data") else crop.getdata()
            lit_n += sum(1 for r, g, b in px if max(r, g, b) > lit)
        if lit_n > chk.get("max_lit", 20):
            problems.append(f"{name}: {lit_n} lit pixels in the margins of {os.path.basename(path)}")
    if pages < chk.get("min_pages", 1):
        problems.append(f"{name}: {pages} black pages found (want {chk.get('min_pages', 1)})")
    return problems


def check_snow(run_dir, chk):
    """A `snow` check (Snowfly Forest's falling snow at 16:9, ROADMAP
    widescreen): the game spawns its flakes in the 320 columns of the 4:3
    picture, and the wide pass repeats the ones at an edge in the opposite
    margin. Flakes move, the margins' other pixels (fog, HUD) hold still, so
    between consecutive widened shots (hires_N.png, from VBlank `from`, default
    800) the margin pixels that changed by at least `delta` (default 25) in
    luma, below the HUD's top rows (y >= `top`, default 36), measure the snow:
    on average per pair at least `min_left` / `min_right` (default 12 / 20; the
    right margin also holds the minimap's few animated pixels, ~8 a pair)."""
    name = chk.get("name", "snow")
    try:
        from PIL import Image, ImageChops
    except ImportError:
        return [f"{name}: Pillow is not installed (pip install pillow)"]
    shots = []
    for path in sorted(glob.glob(os.path.join(run_dir, "shots", "hires_*.png"))):
        m = re.match(r"hires_(\d+)\.png$", os.path.basename(path))
        if m and int(m.group(1)) >= chk.get("from", 800):
            shots.append(path)
    delta, top = chk.get("delta", 25), chk.get("top", 36)
    tot, pairs, prev = [0, 0], 0, None
    for path in shots:
        img = Image.open(path).convert("L")
        if img.width <= 320:
            return [f"{name}: {os.path.basename(path)} is not widened"]
        if prev is not None and prev.size == img.size:
            diff = ImageChops.difference(img, prev).point(lambda v: 255 if v >= delta else 0)
            m0 = (img.width - 320) // 2
            for i, box in enumerate(((0, top, m0, img.height),
                                     (img.width - m0, top, img.width, img.height))):
                px = diff.crop(box)
                px = px.get_flattened_data() if hasattr(px, "get_flattened_data") else px.getdata()
                tot[i] += sum(1 for v in px if v)
            pairs += 1
        prev = img
    if pairs < chk.get("min_pairs", 20):
        return [f"{name}: only {pairs} shot pairs examined (want {chk.get('min_pairs', 20)})"]
    left, right = tot[0] / pairs, tot[1] / pairs
    problems = []
    if left < chk.get("min_left", 12):
        problems.append(f"{name}: left margin changes {left:.1f} px a pair (snow wants "
                        f"{chk.get('min_left', 12)})")
    if right < chk.get("min_right", 20):
        problems.append(f"{name}: right margin changes {right:.1f} px a pair (snow wants "
                        f"{chk.get('min_right', 20)})")
    return problems


def check_pgxp(run_dir, log, chk):
    """A `pgxp` check (Geometry "Clean", docs/notes/hardware-renderer.md):
    the share of 3D polygons whose every vertex has sub-pixel data, from the
    `[perf] snapshot ... clean geometry P of T 3D polygons (M partly)` lines
    (PS1_PRESENT_TIMING=1, one per 600 VBlanks; at least `min_polys` summed
    polygons, default 3000, and a share of at least `min_precise`, default
    0.95), and the cracks (PS1_PGXP_PROBE=1 paints the frame clear magenta
    in the N x shadow and the wide buffers; tools/pgxp_holes.py counts slivers
    at most one PS1 pixel wide between lit samples) per widened shot
    (hires_N.png, N = `scale`, default 3, from VBlank `from`): at most
    `max_cracks` (default 4.0) on average over PS1 rows `rows` (default
    36:184, the HUD-free ones), from at least `min_shots` (default 8) shots.
    `wide = true` counts only the widened shots (not the title or the load)."""
    name = chk.get("name", "pgxp")
    problems = []
    P = T = 0
    for m in re.finditer(r"clean geometry (\d+) of (\d+) 3D polygons", log):
        P += int(m.group(1))
        T += int(m.group(2))
    if T < chk.get("min_polys", 3000):
        problems.append(f"{name}: only {T} 3D polygons counted (want {chk.get('min_polys', 3000)})")
    elif P / T < chk.get("min_precise", 0.95):
        problems.append(f"{name}: {P} of {T} 3D polygons precise ({100 * P / T:.1f}%, want "
                        f"{100 * chk.get('min_precise', 0.95):.0f}%)")
    if "max_cracks" not in chk:
        return problems
    try:
        import importlib.util
        import numpy as np
        from PIL import Image
        spec = importlib.util.spec_from_file_location(
            "pgxp_holes", os.path.join(os.path.dirname(os.path.abspath(__file__)), "pgxp_holes.py"))
        holes = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(holes)
    except ImportError as e:
        return problems + [f"{name}: {e} (pip install numpy pillow)"]
    n = chk.get("scale", 3)
    r0, r1 = (int(v) * n for v in chk.get("rows", "36:184").split(":"))
    tot, shots = 0, 0
    for path in sorted(glob.glob(os.path.join(run_dir, "shots", "hires_*.png"))):
        m = re.match(r"hires_(\d+)\.png$", os.path.basename(path))
        if not m or int(m.group(1)) < chk.get("from", 0):
            continue
        img = np.asarray(Image.open(path).convert("RGB"))
        if chk.get("wide") and img.shape[1] <= 320 * n:
            continue  # the title, a menu or the load: 4:3
        hit = holes.cracks(img, n)
        hit[:r0] = False
        hit[r1:] = False
        tot += int(hit.sum())
        shots += 1
    if shots < chk.get("min_shots", 8):
        problems.append(f"{name}: only {shots} shots examined (want {chk.get('min_shots', 8)})")
    elif tot / shots > chk["max_cracks"]:
        problems.append(f"{name}: {tot / shots:.1f} crack samples per widened frame (max "
                        f"{chk['max_cracks']})")
    return problems


def _hole_rows(img, min_run, edge, flanked=True):
    """The sampled rows (every 4th) of a grayscale image that hold a near-black
    run of at least `min_run` pixels, with bright pixels (> `edge`) on both
    sides when `flanked`."""
    px = list(img.getdata())
    w, rows = img.width, set()
    for y in range(0, img.height, 4):
        row = px[y * w:(y + 1) * w]
        x = 0
        while x < w:
            if row[x] >= 3:
                x += 1
                continue
            e = x
            while e < w and row[e] < 3:
                e += 1
            if e - x >= min_run and (not flanked or (
                    x >= 3 and e + 3 <= w and min(row[x - 3:x]) > edge and
                    min(row[e:e + 3]) > edge)):
                rows.add(y)
            x = e
    return rows


def check_holes(run_dir, chk):
    """A `holes` check (widened cinematic backdrops, docs/notes/
    widescreen-cutscenes.md D1): a black rectangle inside a lit picture. A
    shot is holey when its widened picture (hires_N.png) has at least `rows` (default 6)
    sampled rows (every 4th) with a black run of at least `run` pixels (default
    24) between lit pixels, not counting rows where the 4:3 picture
    (disp_N.png) has such a black run too (the game draws that black itself). At most `max_shots` (default 0) such shots; at
    least `min_lit` (default 20) widened shots must be examined.
    """
    name = chk.get("name", "holes")
    try:
        from PIL import Image
    except ImportError:
        return [f"{name}: Pillow is not installed (pip install pillow)"]
    bad, lit, problems = [], 0, []
    for path in sorted(glob.glob(os.path.join(run_dir, "shots", "hires_*.png"))):
        m = re.match(r"hires_(\d+)\.png$", os.path.basename(path))
        disp = os.path.join(run_dir, "shots", f"disp_{m.group(1)}.png") if m else None
        if not disp or not os.path.exists(disp):
            continue
        d = Image.open(disp).convert("L")
        h = Image.open(path).convert("L")
        if h.width <= 320:
            continue
        lit += 1
        run, edge = chk.get("run", 24), chk.get("edge", 35)
        # (rows whose 4:3 picture is black over a run too are the game's own,
        # like the streaks of a transition)
        own = _hole_rows(d, run, edge, flanked=False)
        if len(_hole_rows(h, run, edge) - own) >= chk.get("rows", 6):
            bad.append(m.group(1))
    if len(bad) > chk.get("max_shots", 0):
        problems.append(f"{name}: black holes in the widened picture of shots {', '.join(bad[:12])}")
    if lit < chk.get("min_lit", 20):
        problems.append(f"{name}: only {lit} widened shots examined (want {chk.get('min_lit', 20)})")
    return problems


RUN_DIRS = {}   # checkpoint name -> its latest run directory (for `from_card`)
EARLY = {}      # run dir -> smoke.py stopped it once the expects matched
EXTRA_ENV = []  # --env: added to every run (fixtures too), e.g. PS1_SPEED_REPORT=1
STATES = {}      # fixture -> save state file made this run (interpreter only)
STATE_BAD = set()  # fixtures whose state failed a checkpoint: back to the card
FALLBACK = set()  # passed only on the card retry after failing from a state
USED_STATE = {}  # checkpoint -> its last run started from a state
NO_STATE = False
REBUILT = set()  # fixtures already remade after a failure in this run


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("names", nargs="*", help="checkpoints to run (default: all)")
    ap.add_argument("--build", action="store_true", help="rebuild the runtime first")
    ap.add_argument("--list", action="store_true", help="list the checkpoints")
    ap.add_argument("--make-fixtures", action="store_true",
                    help="remake every memory-card fixture the selected checkpoints use "
                         "(default: only the missing ones, and any that fails to load)")
    ap.add_argument("-j", "--jobs", type=int, default=max(1, min(6, (os.cpu_count() or 4) // 4)),
                    help="checkpoints to run at once (default: min(6, cores/4)); each run has "
                         "its own run dir, cards and settings. -j 1 is the old sequential run")
    ap.add_argument("--config", default=CONFIG, help="checkpoint file (default: %(default)s)")
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE",
                    help="extra environment for every run, repeatable; e.g. --env PS1_SPEED_REPORT=1")
    ap.add_argument("--cpu", choices=["interp"], default="interp",
                    help="accepted and ignored: the interpreter is the only CPU executor")
    ap.add_argument("--no-state", action="store_true",
                    help="start every from_save checkpoint from the memory card's load script "
                         "(default: from a save state, cached per build, card and load script)")
    ap.add_argument("--framerate", action="store_true",
                    help="also run the checkpoints tagged `framerate = true` (frame-rate "
                         "dependent: frame-cap-*, latency-paced; they need a quiet machine, "
                         "at most 1-2 game copies). Skipped by default; naming one runs it")
    ap.add_argument("--disc", metavar="IMAGE",
                    help="run on another disc image (PS1_DISC), e.g. \"ISO/Vagrant Story "
                         "(Europe).cue\"; its fixtures and states are kept apart, under "
                         "game_assets/test_fixtures/<image name>/. The scripts' USA RAM "
                         "markers are moved to that release's addresses by the runtime")
    ap.add_argument("--strict-state", action="store_true",
                    help="a checkpoint that failed from its save state and passed only "
                         "from the card counts as a failure")
    a = ap.parse_args()
    global NO_STATE
    NO_STATE = a.no_state
    EXTRA_ENV.extend(a.env)
    if a.disc:
        global FIXTURES
        EXTRA_ENV.append("PS1_DISC=" + a.disc)
        slug = re.sub(r"[^A-Za-z0-9]+", "-", os.path.splitext(os.path.basename(a.disc))[0])
        FIXTURES = os.path.join(FIXTURES, slug.strip("-").lower())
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
        # A checkpoint that continues from another's cards (`from_card`) or
        # settings (`from_settings`) needs that one to run first.
        want, byname = set(a.names), {c["name"]: c for c in cps}
        for n in list(want):
            while (byname[n].get("from_card") or byname[n].get("from_settings")
                   or byname[n].get("from_report")):
                n = (byname[n].get("from_card") or byname[n].get("from_settings")
                     or byname[n]["from_report"])
                want.add(n)
        cps = [c for c in cps if c["name"] in want]
    elif not a.framerate:
        skipped = [c["name"] for c in cps if c.get("framerate")]
        cps = [c for c in cps if not c.get("framerate")]
        if skipped:
            print(f"skipping {len(skipped)} framerate checkpoint(s) (--framerate): "
                  + ", ".join(skipped))
    # The port's own text: every id used exists and every literal goes through tr()
    # (tools/check_strings.py). Cheap, so it runs first.
    r = subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "check_strings.py"),
                        "--quiet"], cwd=REPO)
    if r.returncode != 0:
        print("check_strings failed; no checkpoints run")
        return 1
    if a.build:
        # Build once, up front. A failed build must stop the run: otherwise
        # every checkpoint quietly tests the previous executable (on Windows
        # the link also fails while another game instance holds the exe).
        r = subprocess.run([sys.executable, "-I", os.path.join(REPO, "tools", "smoke.py"),
                            "--build-only"], cwd=REPO)
        if r.returncode != 0:
            print("build failed; no checkpoints run")
            return 1
    fixtures = load_fixtures(a.config)
    made = set()
    making = set()  # fixtures whose base is being made (from_save cycle check)

    def ensure(name):
        """The fixture exists (made now if missing or --make-fixtures); False if it can't be."""
        if name in made:
            return True
        if name not in fixtures:
            print(f"  unknown fixture '{name}'")
            return False
        if name in making:
            print(f"  fixture '{name}': from_save cycle")
            return False
        base = fixtures[name].get("from_save")
        if base:
            making.add(name)
            ok = ensure(base)
            making.discard(name)
            if not ok:
                return False
        if a.make_fixtures or not os.path.exists(fixture_path(name)):
            err = make_fixture(name, fixtures[name], fixtures)
            if err:
                print("  " + err)
                return False
        made.add(name)
        return True

    # Fixtures first, one at a time (a `from_save` chain builds on its base),
    # so the parallel runs only ever read them.
    results = {}
    timings = {}
    for cp in cps:
        fx = cp.get("from_save")
        if fx and not ensure(fx):
            results[cp["name"]] = (None, [f"fixture '{fx}' could not be made"])
    # One save state per fixture, interpreter runs only (a state is tied to the
    # build that made it, so it is made here and kept for this run only).
    for sn, c in sorted({state_name(c): c for c in cps
                         if c["name"] not in results and wants_state(c)}.items()):
        err = make_state(sn, c["from_save"], fixtures,
                         c.get("state_load") or fixtures[c["from_save"]]["load"])
        if err:
            print(f"  save state '{sn}' failed ({err[:100]}); its checkpoints use the card")
            STATE_BAD.add(sn)
    lock = threading.RLock()
    total = len(cps)
    finished = [len(results)]

    def run_one(cp):
        t0 = time.time()
        fx = cp.get("from_save")
        run_dir, problems = run(cp, False, fixtures)
        if problems and USED_STATE.get(cp["name"]):
            print(f"  {cp['name']}: failed from the save state ({problems[0][:100]}"
                  + (f"; {os.path.relpath(run_dir, REPO)}" if run_dir else "")
                  + "); retrying from the card", flush=True)
            with lock:
                STATE_BAD.add(state_name(cp))
            run_dir, problems = run(cp, False, fixtures)
            if not problems:
                FALLBACK.add(cp["name"])
        if problems and fx and not cp.get("from_card"):
            with lock:
                if fx not in REBUILT:
                    # The save may be stale (the game's save format or the load
                    # path changed): remake it once and retry before calling it
                    # a failure. Under the lock, so no run copies a card while
                    # it is being rewritten.
                    REBUILT.add(fx)
                    print(f"  {cp['name']}: failed from the saved card ({problems[0][:100]}"
                          + (f"; {os.path.relpath(run_dir, REPO)}" if run_dir else "")
                          + "); remaking the fixture and retrying", flush=True)
                    made.discard(fx)
                    a.make_fixtures = True
                    ok = ensure(fx)
                    a.make_fixtures = False
                    if ok:
                        run_dir, problems = run(cp, False, fixtures)
        if not problems and a.strict_state and cp["name"] in FALLBACK:
            problems = ["passed only from the card; failed from the save state"]
        return run_dir, problems, time.time() - t0

    def finish(cp, run_dir, problems, secs):
        with lock:
            if run_dir and not problems:
                RUN_DIRS[cp["name"]] = run_dir
            timings[cp["name"]] = (secs, EARLY.get(run_dir, False))
            results[cp["name"]] = (run_dir, problems)
            finished[0] += 1
            print(f"[{finished[0]}/{total}] {cp['name']:<22} "
                  + (("PASS (card fallback)" if cp["name"] in FALLBACK else "PASS")
                     if not problems else "FAIL") + f"  {secs:5.0f} s"
                  + (f"  ({problems[0][:100]})" if problems else "")
                  + (f"  {os.path.relpath(run_dir, REPO)}" if run_dir else ""), flush=True)
            for p in problems:
                print("    " + p, flush=True)

    # A checkpoint waits for the one it continues from (cards or settings). One
    # that must run alone (`serial = true`), and any that continue from such a
    # one, goes in a second phase after the parallel batch.
    byname = {c["name"]: c for c in cps}

    def dep(c):
        d = c.get("from_card") or c.get("from_settings") or c.get("from_report")
        return d if d in byname else None

    def serial(c):
        while c:
            if c.get("serial"):
                return True
            c = byname.get(dep(c))
        return False

    todo = [c for c in cps if c["name"] not in results]
    for phase, group in (("parallel", [c for c in todo if not serial(c)]),
                         ("serial", [c for c in todo if serial(c)])):
        jobs = a.jobs if phase == "parallel" else 1
        if not group:
            continue
        if phase == "serial":
            print(f"-- {len(group)} serial checkpoint(s), run alone --", flush=True)
        pending = list(group)
        done = set(c["name"] for c in cps) - set(c["name"] for c in group)
        running = {}
        with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
            while pending or running:
                # Longest first among the ready ones keeps the tail short.
                ready = sorted((c for c in pending if dep(c) is None or dep(c) in done),
                               key=lambda c: -c["seconds"])
                for c in ready:
                    if len(running) >= jobs:
                        break
                    pending.remove(c)
                    running[pool.submit(run_one, c)] = c
                if not running:
                    break
                fin, _ = concurrent.futures.wait(
                    running, return_when=concurrent.futures.FIRST_COMPLETED)
                for f in fin:
                    c = running.pop(f)
                    finish(c, *f.result())
                    done.add(c["name"])
    for name, (run_dir, problems) in results.items():
        if name not in timings:  # fixture could not be made
            print(f"{name:<22} FAIL  " + "; ".join(problems))
    for c in cps:
        if c["name"] in timings:
            secs, early = timings[c["name"]]
            why = results[c["name"]][1]
            print(f"  {c['name']:<22} {secs:6.1f} s  " + ("stopped early" if early else "full run")
                  + (f"  FAIL: {why[0]}" + (f" (+{len(why) - 1} more)" if len(why) > 1 else "")
                     if why else ""))
    failed = [n for n, r in results.items() if r[1]]
    print(f"\n{len(results) - len(failed)}/{len(results)} checkpoints passed"
          f" (-j {a.jobs}, {time.time() - T_START:.0f} s)")
    fell = [n for n in FALLBACK if n in results and not results[n][1]]
    if fell:
        print("passed only from the card (failed from the save state): " + ", ".join(sorted(fell)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
