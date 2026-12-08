#!/usr/bin/env python3
"""CPU benchmark: game speed per CPU executor, and the CPU's own ceiling.

    python -I tools/cpu_bench.py                          # both scenes, interp
    python -I tools/cpu_bench.py --cpu interp,recomp -s 40
    python -I tools/cpu_bench.py --scene battle --device-factor 0.45

Loads a memory-card fixture (game_assets/test_fixtures, see configs/
regress.toml) and lets the scene run at --speed max with PS1_SPEED_REPORT
(game frames per wall second) and, on the interpreter, PS1_INTERP_PROFILE:
a sampler thread records what the game thread is doing (guest code, yield
points, HLE calls, I/O, decoding). The time spent drawing (the libgpu HLE
calls, DrawOTag above all: the software rasterizer runs on the game thread)
is taken out to give the CPU-only ceiling:

    cpu_only_fps = fps / (1 - drawing share)

That is how fast the game would run if rendering cost nothing (a hardware
renderer on its own thread), so the CPU's limit shows apart from the
renderer's. VS runs at 30 game frames/s, so x real time = fps / 30.
--device-factor scales the ceiling to a slower CPU (single-core speed
relative to this machine; Snapdragon 8 Gen 2 is about 0.40-0.50 of an
i9-14900K), as an estimate for an Android handheld.

Scenes: wine-cellar (the field, standing in the Wine Cellar) and battle
(the first fight, menu closed). Runs go to runs/ (ignored).
"""

import argparse
import os
import re
import statistics
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOAD = ("1300:start/20,1800:circle/20,2400:circle/20,3000:circle/20,"
        "wait:0x800F51C0=0x3F/4000")
SCENES = {"wine-cellar": "wine-cellar", "battle": "opening"}
RX_SPEED = re.compile(r"\[speed\] ([\d.]+)x real time .*?, ([\d.]+) game frames/s")
RX_PROF = re.compile(r"\[interp-prof\](.*)\((\d+) samples\)")
RX_ZONE = re.compile(r" (\w+) ([\d.]+)%")
RX_HLE = re.compile(r"(\w+) ([\d.]+)%")


def run(scene, cpu, secs, extra_env):
    tag = f"cpubench-{scene}-{cpu}"
    cmd = [sys.executable, "-I", os.path.join(REPO, "tools", "smoke.py"), "-s", str(secs),
           "--speed", "max", "--shots", "0",
           "--card", os.path.join(REPO, "game_assets", "test_fixtures", SCENES[scene] + ".mcd"),
           "--input", LOAD, "--tag", tag,
           "--env", f"PS1_CPU={cpu}", "--env", "PS1_SPEED_REPORT=1", "--env", "PS1_METRICS=1"]
    if cpu == "interp":
        cmd += ["--env", "PS1_INTERP_PROFILE=1"]
    for e in extra_env:
        cmd += ["--env", e]
    subprocess.run(cmd, cwd=REPO, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    runs = sorted((d for d in os.listdir(os.path.join(REPO, "runs")) if d.endswith(tag)),
                  reverse=True)
    if not runs:
        return None
    log = open(os.path.join(REPO, "runs", runs[0], "run.log"), encoding="utf-8",
               errors="replace").read()
    # Skip the load: the first third of the speed reports.
    speeds = [(float(a), float(b)) for a, b in RX_SPEED.findall(log)]
    speeds = speeds[len(speeds) // 3:]
    profs = RX_PROF.findall(log)
    profs = profs[len(profs) // 3:]
    zones, draw, n = {}, 0.0, 0
    for body, samples in profs:
        w = int(samples)
        zpart, _, hpart = body.partition("; hle:")
        for z, pct in RX_ZONE.findall(zpart):
            zones[z] = zones.get(z, 0.0) + float(pct) * w
        for name, pct in RX_HLE.findall(hpart):
            if name.startswith("libgpu_"):
                draw += float(pct) * w
        n += w
    res = {"dir": runs[0], "fps": statistics.mean(b for _, b in speeds) if speeds else 0.0,
           "vblank_x": statistics.mean(a for a, _ in speeds) if speeds else 0.0}
    if n:
        res["zones"] = {z: v / n for z, v in zones.items()}
        res["draw"] = draw / n
    return res


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--scene", default="wine-cellar,battle", help="wine-cellar, battle (comma list)")
    ap.add_argument("--cpu", default="interp", help="interp, recomp (comma list)")
    ap.add_argument("-s", "--seconds", type=int, default=40)
    ap.add_argument("--device-factor", type=float, default=0.45,
                    help="target CPU's single-core speed relative to this one")
    ap.add_argument("--env", action="append", default=[], help="extra KEY=VALUE")
    a = ap.parse_args()

    rows = []
    for scene in a.scene.split(","):
        for cpu in a.cpu.split(","):
            r = run(scene, cpu, a.seconds, a.env)
            if not r:
                print(f"{scene}/{cpu}: no run")
                continue
            rows.append((scene, cpu, r))
            if "zones" in r:
                z = r["zones"]
                print(f"{scene}/{cpu}: " + ", ".join(f"{k} {v:.1f}%" for k, v in sorted(
                    z.items(), key=lambda kv: -kv[1]) if v >= 0.05) +
                    f"; drawing (libgpu HLE) {r['draw']:.1f}%  [{r['dir']}]")
    print()
    print("| scene | cpu | game frames/s | x real time | drawing | CPU-only frames/s | "
          f"CPU-only x real | x real at {a.device_factor:.2f} CPU |")
    print("|---|---|---|---|---|---|---|---|")
    for scene, cpu, r in rows:
        fps = r["fps"]
        if "draw" in r and r["draw"] < 99:
            ceil = fps / (1 - r["draw"] / 100)
            cells = [f"{r['draw']:.0f}%", f"{ceil:.0f}", f"{ceil / 30:.1f}x",
                     f"{ceil * a.device_factor / 30:.1f}x"]
        else:
            cells = ["-", "-", "-", "-"]
        print(f"| {scene} | {cpu} | {fps:.0f} | {fps / 30:.1f}x | " + " | ".join(cells) + " |")


if __name__ == "__main__":
    main()
