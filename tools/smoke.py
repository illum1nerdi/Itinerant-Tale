#!/usr/bin/env python3
"""Build, run and summarize ItinerantTale.exe for a fixed time.

    python tools/smoke.py                          # 20 s run, shots every 60 vblanks
    python tools/smoke.py --build -s 40 --tag title
    python tools/smoke.py --input "600:start,700:cross" --shots 30
    python tools/smoke.py --env PS1_HLE_TRACE=1 --no-permissive

Each run writes runs/<stamp>-<tag>/ (gitignored):
    run.log       full stdout+stderr (runtime output is unbuffered on Windows)
    shots/*.png   full 1024x512 VRAM filmstrip (shot_*) and the displayed
                  image (disp_*), named by guest VBlank; with a screen filter
                  (--env PS1_FILTER=crt, or PS1_SHOT_FILTERS=all) also the
                  window's look per filter (filt_<vblank>_<filter>); with
                  PS1_SHOT_WINDOW=1 the whole window at its size (win_*)
    summary.txt   what the console prints: exit, progress, error census, shots

Exit status: 0 if the game ran until the timeout (or exited cleanly), 1 if it
crashed/aborted, 2 if the build failed.
"""
import argparse
import collections
import datetime
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build", "game", "ps1recomp", "ps1Runtime", "ItinerantTale.exe" if os.name == "nt" else "ItinerantTale")
CONFIG = "configs/vagrant_story.toml"
MINGW_BIN = r"C:\msys64\mingw64\bin"

# Log lines worth counting.  Keys are census labels, values are regexes.
CENSUS = {
    "unmapped-call": r"unmapped call to (0x[0-9A-Fa-f]+)",
    "missing-hle": r"WARN: function '([^']+)' missing HLE",
    "unregistered": r"unregistered: (\S+)",
    "vsync-timeout": r"VSync: timeout",
    "cd-timeout": r"CD timeout: (\S+)",
    "overlay": r"\[Overlay\] (.*)",
    "exception": r"\[Game\] (?:Exception|Unknown exception|.*cause).*",
    "fatal": r"FATAL.*",
    "abort": r"abort|Assertion",
}


def write_png(path, w, h, rgb):
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))

    def chunk(tag, body):
        c = struct.pack(">I", len(body)) + tag + body
        return c + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 6)))
        f.write(chunk(b"IEND", b""))


def ppm_to_png(ppm, png):
    """Convert a binary P6 PPM; returns mean brightness 0..255."""
    with open(ppm, "rb") as f:
        data = f.read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    if not m:
        return None
    w, h = int(m.group(1)), int(m.group(2))
    rgb = data[m.end():m.end() + w * h * 3]
    if len(rgb) < w * h * 3:
        # Cut short: the run was stopped while the runtime was writing it.
        return None
    write_png(png, w, h, rgb)
    sample = rgb[::97]
    return sum(sample) / max(1, len(sample))


def _cmake_build():
    return subprocess.run(["cmake", "--build", os.path.join(REPO, "build", "game"),
                           "-j", str(os.cpu_count() or 8), "--target", "ps1Runtime"],
                          cwd=REPO, capture_output=True, text=True)


def build():
    # Executables moved aside by an earlier build; deletable once their game exits.
    for old in glob.glob(EXE + ".old-*"):
        try:
            os.remove(old)
        except OSError:
            pass
    r = _cmake_build()
    if r.returncode != 0 and os.name == "nt" and os.path.exists(EXE) and             os.path.basename(EXE) in (r.stdout + r.stderr):
        # Windows can't overwrite an exe another game instance is running, but
        # it can rename it: move it aside and link again.
        try:
            os.replace(EXE, f"{EXE}.old-{int(time.time())}")
            print("build: exe was in use; moved it aside and relinking")
            r = _cmake_build()
        except OSError:
            pass
    if r.returncode != 0:
        errs = [l for l in (r.stdout + r.stderr).splitlines() if "error" in l or "FAILED" in l]
        print("BUILD FAILED\n" + "\n".join(errs[:30]))
        return False
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-s", "--seconds", type=float, default=20)
    ap.add_argument("--build", action="store_true", help="rebuild the runtime first")
    ap.add_argument("--shots", type=int, default=60, help="VRAM dump every N vblanks (0=off)")
    ap.add_argument("--gp0", action="store_true",
                    help="with each shot, write the GP0 packets of the next frame that "
                         "draws to shots/gp0_<vblank>.txt (PS1_GP0_EVERY)")
    ap.add_argument("--input", default="", help='PS1_INPUT_SCRIPT, e.g. "600:start,700:cross" or '
                    '"21500:circle,wait:0x800F51C0=0/1200:triangle@45,+90:down,+30:circle" '
                    '(see runtime/input/input_script.h)')
    ap.add_argument("--env", action="append", default=[], help="extra KEY=VALUE")
    ap.add_argument("--speed", default="",
                    help="emulation speed (PS1_SPEED): e.g. 4, 8 or max; -s stays wall-clock seconds")
    ap.add_argument("--full-intro", action="store_true",
                    help="play the logos and intro movie (default: --skipintro)")
    ap.add_argument("--memcards", default="",
                    help="memory card directory (PS1_MEMCARD_DIR); default: empty cards "
                         "in the run directory, so saves never change a run. Give e.g. "
                         "'memcards' to keep cards between runs (save, then load)")
    ap.add_argument("--card", default="",
                    help="memory card image copied to card1.mcd in the run's fresh card "
                         "directory (a regress fixture: a save to load from)")
    ap.add_argument("--card2", default="",
                    help="memory card image copied to card2.mcd (see --card)")
    ap.add_argument("--extra-card", action="append", default=[], metavar="PATH",
                    help="memory card image copied under its own name (e.g. card7.mcd, "
                         "for the 50-slot save list); repeatable")
    ap.add_argument("--stop-when", action="append", default=[], metavar="REGEX",
                    help="end the run early once every REGEX (repeatable) has matched a line of "
                         "output; the run then settles 2 s and ends as a normal timeout. -s stays "
                         "the upper bound")
    ap.add_argument("--tag", default="smoke")
    ap.add_argument("--build-only", action="store_true",
                    help="build the runtime and exit (non-zero if the build fails)")
    ap.add_argument("--no-permissive", action="store_true",
                    help="do not set PS1_HLE_PERMISSIVE / PS1_DISPATCH_PERMISSIVE")
    ap.add_argument("--tail", type=int, default=25, help="distinct trailing log lines to show")
    a = ap.parse_args()

    if (a.build or a.build_only) and not build():
        return 2
    if a.build_only:
        return 0
    if not os.path.exists(EXE):
        print(f"missing {EXE}; run with --build")
        return 2

    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out = os.path.join(REPO, "runs", f"{stamp}-{a.tag}")
    shots = os.path.join(out, "shots")
    os.makedirs(shots, exist_ok=True)

    env = dict(os.environ)
    if os.name == "nt":
        env["PATH"] = MINGW_BIN + os.pathsep + env.get("PATH", "")
    # Tests keep the presenters' original 800x600 window (players get 3x).
    env.setdefault("PS1_WINDOW_SCALE", "1")
    # ...placed in the left third of the screen, out of the user's way
    # (user request); --env PS1_WINDOW_PLACE=center restores centring.
    env.setdefault("PS1_WINDOW_PLACE", "left-third")
    # Never take focus from the user's active window (user request,
    # 2026-12-08): the window shows without activating.
    env.setdefault("PS1_NO_FOCUS", "1")
    # Silent test runs (user request, 2026-12-08): the SPU still runs and is
    # checked as before; only the host output is muted. --env PS1_VOLUME=1
    # brings sound back for listening tests.
    env.setdefault("PS1_VOLUME", "0")
    # ...and never go full screen (the player default) on the desktop of
    # whoever runs them, whatever their shell exports; only an explicit
    # --env PS1_DISPLAY_MODE=fullscreen (applied below) can.
    env["PS1_DISPLAY_MODE"] = "windowed"
    # A crash in an earlier run must not leave the next one waiting on the
    # "report this crash?" dialog (docs/notes/crash-reports.md).
    env["PS1_NO_CRASH_PROMPT"] = "1"
    # run.log feeds the census, regress.py's regexes and the [Frame N] progress
    # counter: DEBUG (script steps, CD-TRACE, EVT) plus the per-frame counters
    # that the player's default (INFO) hides. The per-transfer [DMA] lines stay
    # off; --env PS1_LOG_LEVEL=debug,frame=trace,dma=trace brings them back
    # (a bare "info" would hide the script/CD-TRACE lines regress.py expects).
    env.setdefault("PS1_LOG_LEVEL", "debug,frame=trace")
    # Input scripts (and PS1_AUTO_CROSS) press the game's own buttons: Circle
    # confirms, Cross cancels. The player default trades them in menus;
    # --env PS1_CONFIRM=modern tests that.
    env.setdefault("PS1_CONFIRM", "original")
    # Never the First Boot setup menu: test runs start the game at once.
    env.setdefault("PS1_FIRST_BOOT", "0")
    # ...and never the player's own settings.toml (menu choices): each run
    # gets its own, so only what the run sets applies.
    env.setdefault("PS1_SETTINGS", os.path.join(out, "settings.toml"))
    # ...nor the player's controls.toml: the Controls screen writes one, so a
    # run gets a scratch path of its own (nothing there: the built-in layout).
    env.setdefault("PS1_CONTROLS", os.path.join(out, "controls.toml"))
    if not a.no_permissive:
        env["PS1_HLE_PERMISSIVE"] = "1"
        env["PS1_DISPATCH_PERMISSIVE"] = "1"
    if a.shots:
        env["PS1_SHOT_EVERY"] = str(a.shots)
        env["PS1_SHOT_DIR"] = shots
        if a.gp0:
            env["PS1_GP0_EVERY"] = str(a.shots)
    env["PS1_MEMCARD_DIR"] = (os.path.join(REPO, a.memcards) if a.memcards
                              else os.path.join(out, "memcards"))
    if a.card:
        os.makedirs(env["PS1_MEMCARD_DIR"], exist_ok=True)
        shutil.copyfile(a.card, os.path.join(env["PS1_MEMCARD_DIR"], "card1.mcd"))
    if a.card2:
        os.makedirs(env["PS1_MEMCARD_DIR"], exist_ok=True)
        shutil.copyfile(a.card2, os.path.join(env["PS1_MEMCARD_DIR"], "card2.mcd"))
    for extra in a.extra_card:
        os.makedirs(env["PS1_MEMCARD_DIR"], exist_ok=True)
        shutil.copyfile(extra, os.path.join(env["PS1_MEMCARD_DIR"], os.path.basename(extra)))
    if a.input:
        env["PS1_INPUT_SCRIPT"] = a.input
    if not a.full_intro:
        env["PS1_SKIP_INTRO"] = "1"
    if a.speed:
        env["PS1_SPEED"] = a.speed
    for kv in a.env:
        k, _, v = kv.partition("=")
        env[k] = v

    log_path = os.path.join(out, "run.log")
    t0 = time.time()
    with open(log_path, "wb") as log:
        p = subprocess.Popen([EXE, "--config", CONFIG], cwd=REPO, env=env,
                             stdout=log, stderr=subprocess.STDOUT)
        stop_rx = [re.compile(r) for r in a.stop_when]
        pending = set(range(len(stop_rx)))
        stopped_at = None
        deadline = t0 + a.seconds
        rc, timed_out = None, False
        pos, partial = 0, b""
        while True:
            rc = p.poll()
            if rc is not None:
                break
            now = time.time()
            if now >= deadline:
                p.kill()
                p.wait()
                rc, timed_out = None, True
                break
            if stop_rx and stopped_at is None:
                try:
                    with open(log_path, "rb") as rf:
                        rf.seek(pos)
                        chunk = rf.read()
                except OSError:
                    chunk = b""
                pos += len(chunk)
                data = partial + chunk
                *whole, partial = data.split(b"\n")
                for ln in whole:
                    t = ln.decode("utf-8", "replace")
                    for i in list(pending):
                        if stop_rx[i].search(t):
                            pending.discard(i)
                if not pending:
                    stopped_at = now - t0
                    deadline = min(deadline, now + 2.0)
            time.sleep(0.2)
    elapsed = time.time() - t0

    text = open(log_path, "rb").read().decode("utf-8", "replace")
    lines = text.splitlines()

    census = collections.OrderedDict()
    for label, rx in CENSUS.items():
        c = collections.Counter()
        for l in lines:
            m = re.search(rx, l)
            if m:
                c[m.group(1) if m.groups() else m.group(0)[:100]] += 1
        if c:
            census[label] = c

    frames = re.findall(r"\[Frame (\d+)\]", text)
    clocks = [l for l in lines if l.startswith("[clocks]")]

    # shot_*: the whole VRAM; disp_*: what the display shows (display area,
    # 15- or 24-bit); filt_*: the window's look through a screen filter;
    # win_*: the whole window at its size (PS1_SHOT_WINDOW).
    shot_rows, disp_rows, filt_rows, win_rows = [], [], [], []
    for ppm in sorted(glob.glob(os.path.join(shots, "*.ppm"))):
        png = ppm[:-4] + ".png"
        b = ppm_to_png(ppm, png)
        os.remove(ppm)
        if b is None:
            # A dump cut short when the run was stopped (a run ended by
            # --stop-when or the timeout can catch the runtime mid-write): not
            # a shot. Counting it once crashed this report (no summary.txt).
            continue
        name = os.path.basename(png)
        (disp_rows if name.startswith("disp_") else
         filt_rows if name.startswith("filt_") else
         win_rows if name.startswith("win_") else shot_rows).append((name, b))

    tail, seen = [], set()
    for l in reversed(lines):
        key = re.sub(r"\d+", "#", l)
        if key in seen or l.startswith("[pad]"):
            continue
        seen.add(key)
        tail.append(l)
        if len(tail) >= a.tail:
            break
    tail.reverse()

    if timed_out:
        status = (f"stopped early at {stopped_at:.1f}s (all --stop-when matched)"
                  if stopped_at is not None else f"ran until timeout ({a.seconds:.0f}s)")
        ok = True
    else:
        code = rc if rc is not None else -1
        if code < 0:
            code &= 0xFFFFFFFF
        status = f"exited after {elapsed:.1f}s with code {rc} (0x{code:08X})"
        ok = rc == 0

    rep = [f"run: {os.path.relpath(out, REPO)}", f"status: {status}",
           f"host frames: {frames[-1] if frames else 0}  log lines: {len(lines)}"]
    if clocks:
        rep.append(clocks[-1])
    rep.append("census:")
    if not census:
        rep.append("  (nothing notable)")
    for label, c in census.items():
        top = ", ".join(f"{k} x{v}" for k, v in c.most_common(6))
        rep.append(f"  {label:14} {sum(c.values()):6}  {top}")
    rep.append(f"shots: {len(shot_rows)}")
    if shot_rows:
        lit = [s for s in shot_rows if s[1] and s[1] > 2]
        rep.append(f"  non-black: {len(lit)}  first: {shot_rows[0][0]}  last: {shot_rows[-1][0]}"
                   f" (brightness {shot_rows[-1][1]:.1f})")
        changes = []
        prev = None
        for name, b in shot_rows:
            if prev is None or abs((b or 0) - prev) > 1.5:
                changes.append(f"{name}:{(b or 0):.0f}")
            prev = b or 0
        rep.append("  brightness changes: " + " ".join(changes[:20]))
    if disp_rows:
        lit = [s for s in disp_rows if s[1] and s[1] > 2]
        rep.append(f"  display non-black: {len(lit)}/{len(disp_rows)}"
                   + (f"  first lit: {lit[0][0]}  last lit: {lit[-1][0]}" if lit else ""))
    if filt_rows:
        rep.append(f"  filter shots: {len(filt_rows)}  last: {filt_rows[-1][0]}")
    if win_rows:
        lit = [s for s in win_rows if s[1] and s[1] > 2]
        rep.append(f"  window shots: {len(win_rows)}  non-black: {len(lit)}"
                   f"  last: {win_rows[-1][0]}")
    rep.append("log tail (distinct):")
    rep += ["  " + l[:200] for l in tail]
    report = "\n".join(rep)
    with open(os.path.join(out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write(report + "\n")
    print(report)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
