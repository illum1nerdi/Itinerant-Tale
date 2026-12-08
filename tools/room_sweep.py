#!/usr/bin/env python3
"""Room sweep: warp into every room the debug warp knows and flag problems.

    python -I tools/room_sweep.py                    # every room, 4 processes
    python -I tools/room_sweep.py --rooms 40:0,40:1  # just these
    python -I tools/room_sweep.py --zones 13,14 -j 2
    python -I tools/room_sweep.py --list             # print the room ids only

Gets the room list (PS1_DEBUG=1 PS1_WARP=list), then runs the game from a
memory-card fixture (default `maxed`, with the invincible cheat) and warps
room after room with the comma-list warp, in batches of --batch rooms per
process. A batch that crashes or stops making progress (no arrival within
--stuck wall seconds) is killed; the room it was on is recorded and the
batch resumes at the next room in a new process. Batches run --jobs at a
time, each with its own memory-card and settings folders.

Per room: arrived or not (and the VBlanks it took), wall time, a screenshot
--shot-after VBlanks after arrival (PS1_WARP_SHOT; vs_warp.cpp), the error
census of that room's part of the log, and whether the frame is black or
uniform. Output (all ignored or outside the repo; it shows game data):
    runs/room_sweep-<stamp>/report.md, rooms.csv, batch logs, png shots
    C:/tmp/room_sweep/<stamp>/contact_NN.png   contact sheets
"""

import argparse
import collections
import concurrent.futures as cf
import csv
import datetime
import os
import re
import shutil
import subprocess
import sys
import threading
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(REPO, "build", "game", "ps1recomp", "ps1Runtime", "ItinerantTale.exe")
CONFIG = "configs/vagrant_story.toml"
MINGW_BIN = r"C:\msys64\mingw64\bin"
FIXTURES = os.path.join(REPO, "game_assets", "test_fixtures")
SHEETS = r"C:\tmp\room_sweep"
# The fixtures' load script (configs/regress.toml): Title > CONTINUE > slot 1 >
# file 1 > "Game loaded.", then the field's menu state.
LOAD = ("1300:start/20,1800:circle/20,2400:circle/20,3000:circle/20,"
        "wait:0x800F51C0=0x3F/4000")

# Per-room error census (regexes over that room's slice of the log).
CENSUS = {
    "unmapped": r"unmapped call to (0x[0-9A-Fa-f]+)",
    "dispatch": r"\[DISPATCH\] (?:Unknown target|FATAL)[^\n]*?(0x[0-9A-Fa-f]+)",
    "missing-hle": r"WARN: function '([^']+)' missing HLE",
    "unregistered": r"unregistered: (\S+)",
    "gp0": r"Unknown GP0 opcode:? (0x[0-9A-Fa-f]+)",
    "gp1": r"Unknown GP1 opcode (0x[0-9A-Fa-f]+)",
    "cdrom": r"\[CDROM\] Unknown command: (0x[0-9A-Fa-f]+)",
    "cd-timeout": r"CD timeout: (\S+)",
    "vsync-timeout": r"(VSync: timeout)",
    "overlay": r"\[Overlay\] (?:WARN|unknown|no match|miss)[^\n]*",
    "exception": r"\[Game\] (Exception[^\n]*|Unknown exception)",
    "fatal": r"(FATAL[^\n]{0,80})",
    "abort": r"(Assertion[^\n]{0,80}|abort\(\))",
    "stall": r"\[stall\] (#\d+[^\n]{0,80})",
    "warp-skip": r"\[warp\] ((?:zone \d+ has|no door leads)[^\n]*)",
    # The cached interpreter (run with PS1_CPU=interp in the environment).
    "interp": r"\[interp\] ((?:unknown target|invalid instruction|branch in a delay slot|"
              r"VERIFY)[^\n]{0,80})",
}

RX_FROM = re.compile(r"\[warp\] vsync=(\d+) from \S+ .*? to zone (\d+) room (\d+) ")
RX_ARR = re.compile(r"\[warp\] vsync=(\d+) arrived: zone (\d+) room (\d+) .*?, (\d+) VBlanks")
RX_SKIP = re.compile(r"\[warp\] (?:zone (\d+) has \d+ rooms; no room (\d+)|"
                     r"no door leads into (\d+):(\d+))")
RX_SHOT = re.compile(r"\[warp\] vsync=(\d+) shot (\d+):(\d+)")
RX_LIST = re.compile(r"\[warp\]   (\d+):(\d+) scene (\d+) (.*)$")
RX_LISTHDR = re.compile(r"\[warp\] (\d+) named rooms")


def base_env(run_dir, card, extra):
    env = dict(os.environ)
    env["PATH"] = MINGW_BIN + os.pathsep + env.get("PATH", "")
    mc = os.path.join(run_dir, "memcards")
    os.makedirs(mc, exist_ok=True)
    shutil.copyfile(card, os.path.join(mc, "card1.mcd"))
    env.update({
        "PS1_WINDOW_SCALE": "1", "PS1_WINDOW_PLACE": "left-third",
        "PS1_DISPLAY_MODE": "windowed", "PS1_CONFIRM": "original",
        "PS1_FIRST_BOOT": "0", "PS1_SETTINGS": os.path.join(run_dir, "settings.toml"),
        "PS1_HLE_PERMISSIVE": "1", "PS1_DISPATCH_PERMISSIVE": "1",
        "PS1_MEMCARD_DIR": mc, "PS1_SKIP_INTRO": "1", "PS1_DEBUG": "1",
        "PS1_SAVE_LIST": "classic", "PS1_INPUT_SCRIPT": LOAD,
    })
    env.update(extra)
    return env


def run_proc(run_dir, env, on_line, stuck, max_s):
    """Run the exe; on_line(text) -> True means progress. Kills the process
    after `stuck` s without progress or `max_s` in all. Returns (rc, why)."""
    log_path = os.path.join(run_dir, "run.log")
    with open(log_path, "wb") as log:
        p = subprocess.Popen([EXE, "--config", CONFIG], cwd=REPO, env=env,
                             stdout=log, stderr=subprocess.STDOUT)
        t0 = last = time.time()
        pos, partial, why = 0, b"", ""
        while True:
            rc = p.poll()
            with open(log_path, "rb") as rf:
                rf.seek(pos)
                chunk = rf.read()
            pos += len(chunk)
            *whole, partial = (partial + chunk).split(b"\n")
            for ln in whole:
                r = on_line(ln.decode("utf-8", "replace").rstrip("\r"))
                if r == "stop":
                    why = "done"
                elif r:
                    last = time.time()
            if rc is not None:
                return rc, why or "exited"
            now = time.time()
            if why == "done" or now - last > stuck or now - t0 > max_s:
                p.kill()
                p.wait()
                return None, why or ("stuck" if now - last > stuck else "max-time")
            time.sleep(0.25)


def get_list(out, card, a):
    d = os.path.join(out, "list")
    os.makedirs(d, exist_ok=True)
    env = base_env(d, card, {"PS1_WARP": "list", "PS1_SPEED": "max"})
    rooms, want = [], [None]

    def on_line(t):
        m = RX_LISTHDR.search(t)
        if m:
            want[0] = int(m.group(1))
            return True
        m = RX_LIST.search(t)
        if m:
            rooms.append((int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)))
            # The header counts entries with room numbers >= 1 only; stop a
            # little after the last line arrives (see below).
            return True
        if want[0] is not None and rooms and not RX_LIST.search(t):
            return "stop"
        return False

    run_proc(d, env, on_line, a.stuck * 3, 300)
    return rooms


class Batch:
    def __init__(self, idx, rooms):
        self.idx, self.rooms = idx, rooms


def run_batch(out, card, a, batch, results, lock):
    """Runs one batch, resuming after a crash/stall from the next room."""
    todo = list(batch.rooms)
    attempt = 0
    while todo:
        attempt += 1
        d = os.path.join(out, f"b{batch.idx:03}_{attempt}")
        shots = os.path.join(d, "shots")
        os.makedirs(shots, exist_ok=True)
        extra = {
            "PS1_WARP": ",".join(f"{z}:{r}" for z, r in todo),
            "PS1_WARP_DWELL": str(a.dwell),
            "PS1_WARP_SHOT": f"{shots}:{a.shot_after}",
            "PS1_SPEED": a.speed,
            "PS1_CHEATS": a.cheats,
            # A coarse filmstrip of the displayed frame (VRAM dumps deleted):
            # the last screen of a room that never arrives.
            "PS1_SHOT_EVERY": "600", "PS1_SHOT_DIR": shots,
        }
        if a.advance != "none":
            # Per room: once zoneContext names it (zndId, mapId) and the
            # load has begun, press the button while Ashley isn't free to
            # move (control mode 0x800F196C != 1): first-visit scenes and
            # their dialogue move on as a player's presses would.
            # The load's last Circle can open the attack target sphere ("No
            # target in range!"), which holds the field busy until a press:
            # Cross cancels it.
            # The presses must outlast the longest scene chain: The Faerie
            # Circle (40:21) plays ~20000 VBlanks of scenes at max speed, and
            # how many VBlanks a game frame takes at max speed depends on the
            # CPU executor (more on the interpreter), so a 20000 cap ran out
            # mid-dialogue there on interp. A real hang is still caught by
            # --stuck (wall seconds without a warp line).
            steps = [LOAD, "+60:cross/20"]
            for z, r in todo:
                steps += [f"wait:0x800F1880={z}/200000", f"wait:0x800F18B4={r}/200000",
                          "wait:0x80000000=0x99/240",
                          f"wait:0x800F196C=1/{a.advance_max}:{a.advance}"]
            extra["PS1_INPUT_SCRIPT"] = ",".join(steps)
        env = base_env(d, card, extra)
        st = {"cur": None, "t": time.time(), "lines": [], "done": set(), "skipped": set()}
        per = {}  # (z, r) -> record

        def rec(key):
            return per.setdefault(key, {"zone": key[0], "room": key[1], "status": "pending",
                                        "vblanks": "", "wall_s": "", "shot": "",
                                        "dir": os.path.relpath(d, out), "lines": []})

        def on_line(t):
            m = RX_FROM.search(t)
            if m:
                key = (int(m.group(2)), int(m.group(3)))
                st["cur"] = key
                st["t"] = time.time()
                rec(key)["status"] = "warping"
                rec(key)["lines"].append(t)
                return True
            m = RX_SKIP.search(t)
            if m:
                g = m.groups()
                key = (int(g[0]), int(g[1])) if g[0] else (int(g[2]), int(g[3]))
                r = rec(key)
                r["status"] = "skipped"
                r["lines"].append(t)
                st["done"].add(key)
                st["cur"] = None
                return True
            m = RX_ARR.search(t)
            if m and st["cur"]:
                key = st["cur"]
                r = rec(key)
                got = (int(m.group(2)), int(m.group(3)))
                r["status"] = "arrived" if got == key else f"arrived-elsewhere {got[0]}:{got[1]}"
                r["vblanks"] = int(m.group(4))
                r["wall_s"] = round(time.time() - st["t"], 1)
                r["lines"].append(t)
                return True
            m = RX_SHOT.search(t)
            if m:
                key = (int(m.group(2)), int(m.group(3)))
                if st["cur"] and st["cur"] != key and st["cur"] in per:
                    key = st["cur"]
                r = rec(key if key in per else st["cur"] or key)
                r["shot"] = os.path.join(shots, f"warp_{m.group(2)}_{m.group(3)}.ppm")
                r["lines"].append(t)
                st["done"].add(st["cur"] or key)
                if st["done"] >= set(todo):
                    return "stop"
                return True
            if st["cur"]:
                rec(st["cur"])["lines"].append(t)
            # Rooms that never become idle still advance the filmstrip.
            return False

        rc, why = run_proc(d, env, on_line, a.stuck, a.batch_max)
        # Delete the filmstrip's VRAM dumps; keep the displayed frames.
        for f in os.listdir(shots):
            if f.startswith("shot_"):
                os.remove(os.path.join(shots, f))
        crashed = rc not in (None, 0)
        nxt = []
        # Ended after a room's shot, before the next warp began: the game
        # never let the warp go on (not idle) or died in that room.
        last_done = [k for k in todo if k in st["done"] and k in per]
        if last_done and why != "done" and st["cur"] in (None, last_done[-1]):
            r = per[last_done[-1]]
            if r["status"] == "arrived" and todo.index(last_done[-1]) + 1 < len(todo)                     and todo[todo.index(last_done[-1]) + 1] not in per:
                r["status"] = ("arrived, then " + ("crash" if crashed else why) +
                               ("" if rc in (None, 0) else f" (exit {rc})"))
                disp = sorted(f for f in os.listdir(shots) if f.startswith("disp_"))
                if disp:
                    r["after_shot"] = os.path.join(shots, disp[-1])
        for i, key in enumerate(todo):
            r = per.get(key)
            if key in st["done"]:
                continue
            if r is None:
                nxt = todo[i:]
                break
            # The room the batch ended on.
            if r["status"] == "arrived":
                r["status"] = "arrived-no-shot"
            elif r["status"] == "warping":
                r["status"] = "stuck" if why == "stuck" else ("crash" if crashed else why)
            if crashed:
                r["status"] += f" (exit {rc})"
            disp = sorted(f for f in os.listdir(shots) if f.startswith("disp_"))
            if disp and not r["shot"]:
                r["shot"] = os.path.join(shots, disp[-1])
            st["done"].add(key)
            nxt = todo[i + 1:]
            break
        with lock:
            for key, r in per.items():
                results[key] = r
        if nxt == todo:  # nothing happened at all (e.g. load failed)
            with lock:
                for key in todo:
                    results.setdefault(key, {"zone": key[0], "room": key[1],
                                             "status": f"not-run ({why})", "vblanks": "",
                                             "wall_s": "", "shot": "", "dir": d, "lines": []})
            return
        print(f"  batch {batch.idx} part {attempt}: {len(todo) - len(nxt)} rooms, "
              f"ended {why}{'' if rc in (None, 0) else f' rc={rc}'}", flush=True)
        todo = nxt


def ppm_load(path):
    from PIL import Image
    return Image.open(path).convert("RGB")


def analyse(r):
    """Brightness and uniformity of the room's shot; writes a png next to it."""
    import numpy as np
    p = r.get("shot")
    if not p or not os.path.exists(p):
        return
    img = ppm_load(p)
    a = np.asarray(img, dtype=np.float32)
    r["mean"] = round(float(a.mean()), 1)
    r["std"] = round(float(a.std()), 1)
    q = (np.asarray(img)[:, :, 0] // 8).astype(np.int32) * 1024 + \
        (np.asarray(img)[:, :, 1] // 8) * 32 + np.asarray(img)[:, :, 2] // 8
    vals, counts = np.unique(q, return_counts=True)
    r["top_frac"] = round(float(counts.max()) / q.size, 2)
    png = p[:-4] + ".png"
    img.save(png)
    r["png"] = png
    flags = []
    if r["mean"] < 6:
        flags.append("black")
    elif r["std"] < 6 or r["top_frac"] > 0.9:
        flags.append("uniform")
    r["image"] = ",".join(flags)


def contact_sheets(rows, outdir, label):
    from PIL import Image, ImageDraw
    os.makedirs(outdir, exist_ok=True)
    tw, th, cols, per = 192, 144, 8, 48
    pages = []
    for pi in range(0, len(rows), per):
        chunk = rows[pi:pi + per]
        nrows = (len(chunk) + cols - 1) // cols
        sheet = Image.new("RGB", (cols * tw, nrows * (th + 14)), (40, 40, 40))
        d = ImageDraw.Draw(sheet)
        for i, r in enumerate(chunk):
            x, y = (i % cols) * tw, (i // cols) * (th + 14)
            if r.get("png"):
                im = Image.open(r["png"]).convert("RGB")
                im.thumbnail((tw - 2, th - 2))
                sheet.paste(im, (x + 1, y + 1))
            bad = r["status"] != "arrived" or r.get("census") or r.get("image")
            d.text((x + 2, y + th), f"{r['zone']}:{r['room']} {r['status'][:14]}"
                   f"{' ' + r.get('image', '') if r.get('image') else ''}",
                   fill=(255, 90, 90) if bad else (220, 220, 220))
        path = os.path.join(outdir, f"{label}_{pi // per + 1:02}.png")
        sheet.save(path)
        pages.append(path)
    return pages


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fixture", default="maxed", help="memory-card fixture (game_assets/test_fixtures)")
    ap.add_argument("--rooms", default="", help="zone:room list instead of the whole list")
    ap.add_argument("--zones", default="", help="only these zones (comma list)")
    ap.add_argument("--list", action="store_true", help="print the room ids and exit")
    ap.add_argument("--batch", type=int, default=20, help="rooms per process")
    ap.add_argument("-j", "--jobs", type=int, default=4, help="processes at a time")
    ap.add_argument("--speed", default="max", help="PS1_SPEED")
    ap.add_argument("--cheats", default="invincible", help="PS1_CHEATS")
    ap.add_argument("--dwell", type=int, default=180,
                    help="VBlanks at least in each room before the next warp")
    ap.add_argument("--shot-after", type=int, default=120, help="VBlanks after arrival")
    ap.add_argument("--stuck", type=float, default=45,
                    help="wall seconds without progress before a batch is killed")
    ap.add_argument("--batch-max", type=float, default=1200, help="wall seconds per process")
    ap.add_argument("--advance", default="circle@60",
                    help="button@every pressed in each room while Ashley isn't free to move "
                         "(first-visit scenes, dialogue); 'none' for no presses")
    ap.add_argument("--advance-max", type=int, default=100000,
                    help="VBlanks to keep pressing --advance in one room before giving up")
    a = ap.parse_args()

    card = os.path.join(FIXTURES, a.fixture + ".mcd")
    if not os.path.exists(card):
        print(f"missing fixture {card}; make it with tools/regress.py --make-fixtures")
        return 2
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    out = os.path.join(REPO, "runs", f"room_sweep-{stamp}")
    os.makedirs(out, exist_ok=True)
    t0 = time.time()

    names = {}
    if a.rooms:
        rooms = [tuple(int(x) for x in s.split(":")[:2]) for s in a.rooms.split(",") if s]
    else:
        listed = get_list(out, card, a)
        if not listed:
            print("no room list (PS1_WARP=list printed nothing)")
            return 1
        names = {(z, r): (sc, n) for z, r, sc, n in listed}
        rooms = sorted(names)
        print(f"room list: {len(rooms)} rooms in {len({z for z, _ in rooms})} zones")
        if a.zones:
            zs = {int(z) for z in a.zones.split(",")}
            rooms = [k for k in rooms if k[0] in zs]
    if a.list:
        print(" ".join(f"{z}:{r}" for z, r in rooms))
        return 0

    batches = [Batch(i, rooms[i:i + a.batch]) for i in range(0, len(rooms), a.batch)]
    print(f"sweeping {len(rooms)} rooms in {len(batches)} batches, {a.jobs} at a time -> {out}",
          flush=True)
    results, lock = {}, threading.Lock()
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        futs = [ex.submit(run_batch, out, card, a, b, results, lock) for b in batches]
        for f in cf.as_completed(futs):
            f.result()

    rows = []
    for key in rooms:
        r = results.get(key) or {"zone": key[0], "room": key[1], "status": "not-run",
                                 "vblanks": "", "wall_s": "", "shot": "", "dir": "", "lines": []}
        text = "\n".join(r["lines"])
        cen = {}
        for label, rx in CENSUS.items():
            c = collections.Counter(m.group(1) if m.groups() else m.group(0)
                                    for m in re.finditer(rx, text))
            if label == "warp-skip":
                continue
            if c:
                cen[label] = c
        r["census"] = cen
        r["census_text"] = "; ".join(
            f"{k}: " + ", ".join(f"{v} x{n}" for v, n in c.most_common(3)) for k, c in cen.items())
        analyse(r)
        sc, nm = names.get(key, ("", ""))
        r["scene"], r["name"] = sc, nm
        rows.append(r)

    sheets = contact_sheets(rows, os.path.join(SHEETS, stamp), "contact")
    with open(os.path.join(out, "rooms.csv"), "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["zone", "room", "scene", "name", "status", "vblanks", "wall_s", "mean",
                    "std", "top_frac", "image", "census", "shot"])
        for r in rows:
            w.writerow([r["zone"], r["room"], r["scene"], r["name"], r["status"], r["vblanks"],
                        r["wall_s"], r.get("mean", ""), r.get("std", ""), r.get("top_frac", ""),
                        r.get("image", ""), r["census_text"], r.get("png", "")])

    st = collections.Counter(r["status"].split(" (")[0] for r in rows)
    bad = [r for r in rows if r["status"] != "arrived" or r["census"] or r.get("image")]
    rep = [f"# Room sweep {stamp}", "",
           f"Rooms: {len(rows)}; fixture {a.fixture}; speed {a.speed}; batches of {a.batch}, "
           f"{a.jobs} at a time; {time.time() - t0:.0f} s wall.", "",
           "Status: " + ", ".join(f"{k} {v}" for k, v in st.most_common()), "",
           f"Image flags: black {sum(1 for r in rows if r.get('image') == 'black')}, "
           f"uniform {sum(1 for r in rows if r.get('image') == 'uniform')}", "",
           "Contact sheets: " + ", ".join(sheets), "", "## Rooms with a problem", "",
           "| room | status | VBlanks | image | census |", "|---|---|---|---|---|"]
    for r in bad:
        rep.append(f"| {r['zone']}:{r['room']} | {r['status']} | {r['vblanks']} | "
                   f"{r.get('image', '')} | {r['census_text']} |")
    agg = collections.defaultdict(list)
    for r in rows:
        for k, c in r["census"].items():
            for v in c:
                agg[f"{k} {v}"].append(f"{r['zone']}:{r['room']}")
    rep += ["", "## Census by cause", ""]
    for k, ids in sorted(agg.items(), key=lambda kv: -len(kv[1])):
        rep.append(f"- {k}: {len(ids)} rooms: {' '.join(ids[:40])}")
    vb = [r["vblanks"] for r in rows if isinstance(r["vblanks"], int)]
    if vb:
        vb.sort()
        rep += ["", f"Arrival VBlanks: median {vb[len(vb) // 2]}, max {vb[-1]}"]
    with open(os.path.join(out, "report.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(rep) + "\n")
    print("\n".join(rep[:12]))
    print(f"report: {os.path.join(out, 'report.md')}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
