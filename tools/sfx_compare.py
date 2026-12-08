#!/usr/bin/env python3
"""SPU register-stream comparison for sound effects.

Reads SPU traces: one line per register access, "<tick> W|R <offset> <value>"
in hex (offset from 1F801C00h, tick = the sound driver's u16 tick counter
0x8002F54C). Our runtime writes them with PS1_SPU_TRACE=<path>
PS1_SPU_TRACE_TICK=0x8002F54C; `ds` records the same stream from DuckStation
through its GDB server (write watchpoints on the SPU registers).

  stats <trace>             key-ons, and how the sound driver saw its voices:
                            ENVX (0x0C) reads of 0 within a few ticks of a
                            key-on free a voice that is still sounding
                            (docs/notes/sound-driver.md)
  kons <trace>              each key-on: tick, voice, start/repeat address,
                            pitch, ADSR, volume (the registers as written)
  timing <trace>            how far apart the mixer played key-ons/key-offs
                            (K lines, our runtime only) against the driver
                            ticks that wrote them (183.75 samples a tick)
  diff <ours> <reference>   lines the two key-on streams up by sample start
                            address and reports where they disagree
  ds --cue <cue> --out <trace> [--when ADDR=VAL] [--ticks N]
                            record the reference stream from DuckStation
                            (--audio SECS: its sound instead, to a WAV)

Traces are derived from the game: keep them in runs/ (ignored).
"""

import argparse
import difflib
import os
import sys
import time

KON_LO, KON_HI, KOFF_LO, KOFF_HI = 0x188, 0x18A, 0x18C, 0x18E


def read_trace(path):
    out = []
    with open(path) as f:
        for line in f:
            p = line.split()
            if len(p) < 4 or p[0].startswith("#"):
                continue
            out.append((int(p[0], 16), p[1], int(p[2], 16), int(p[3], 16)))
    return out


def bits_of(offset, value):
    return value if offset in (KON_LO, KOFF_LO) else value << 16


def key_ons(trace):
    """(tick, voice, regs) per key-on; regs = the voice's 8 registers as last
    written before the KON."""
    shadow = [[0] * 8 for _ in range(24)]
    out = []
    for tick, kind, off, val in trace:
        if kind != "W":
            continue
        if off < 0x180:
            shadow[off // 16][(off % 16) // 2] = val
        elif off in (KON_LO, KON_HI):
            b = bits_of(off, val)
            for v in range(24):
                if b >> v & 1:
                    out.append((tick, v, tuple(shadow[v])))
    return out


def stats(trace, window=60):
    kon_tick = {}
    kons = koffs = same_tick = 0
    reads = zero = 0
    by_age = {}
    koff_tick = {}
    for tick, kind, off, val in trace:
        if kind == "W" and off in (KON_LO, KON_HI, KOFF_LO, KOFF_HI):
            b = bits_of(off, val)
            for v in range(24):
                if not b >> v & 1:
                    continue
                if off in (KON_LO, KON_HI):
                    kons += 1
                    kon_tick[v] = tick
                    if koff_tick.get(v) == tick:
                        same_tick += 1
                else:
                    koffs += 1
                    koff_tick[v] = tick
        elif kind == "R" and off < 0x180 and off % 16 == 0x0C:
            v = off // 16
            if v in kon_tick and koff_tick.get(v, -1) != kon_tick[v]:
                age = (tick - kon_tick[v]) & 0xFFFF
                if 1 <= age <= window and (koff_tick.get(v) is None or
                                          ((koff_tick[v] - kon_tick[v]) & 0xFFFF) > age):
                    reads += 1
                    if val == 0:
                        zero += 1
                        by_age[age] = by_age.get(age, 0) + 1
    ticks = (trace[-1][0] - trace[0][0]) & 0xFFFF if trace else 0
    return {"ticks": ticks, "kons": kons, "koffs": koffs, "koff_kon_same_tick": same_tick,
            "envx_reads_after_kon": reads, "envx_zero_after_kon": zero,
            "zero_by_age": dict(sorted(by_age.items()))}


def timing(trace):
    """Pairs each KON/KOFF write (W, tick) with its replay in the mixer (K,
    sample) and compares their spacing: ticks are 44100/240 = 183.75 samples
    apart, so a gap of N ticks should sound N*183.75 samples apart."""
    writes = [(t, o) for t, k, o, v in trace
              if k == "W" and KON_LO <= o <= KOFF_HI and v]
    heard = [(t, o) for t, k, o, v in trace if k == "K"]
    skip = sum(1 for t, o in writes if t == 0)  # boot-time writes, before the driver
    writes, heard = writes[skip:], heard[skip:]
    bad = sum(1 for (_, a), (_, b) in zip(writes, heard) if a != b)
    if bad:
        print(f"warning: {bad} write/replay pairs disagree on the register")
    # The K lines carry the sample clock in the tick column.
    n = min(len(writes), len(heard))
    errs = []
    collapsed = 0
    for i in range(1, n):
        dt = (writes[i][0] - writes[i - 1][0]) & 0xFFFF
        if dt == 0 or dt > 240:
            continue
        ds = heard[i][0] - heard[i - 1][0]
        want = dt * 183.75
        errs.append((ds - want) / 44.1)  # ms
        if ds < want / 2:
            collapsed += 1
    if not errs:
        return {"pairs": n}
    errs.sort()
    pct = lambda q: round(errs[min(len(errs) - 1, int(q * len(errs)))], 2)
    return {"pairs": n, "spaced_events": len(errs),
            "error_ms_p5_p50_p95": (pct(0.05), pct(0.5), pct(0.95)),
            "mean_abs_error_ms": round(sum(abs(e) for e in errs) / len(errs), 2),
            "collapsed_to_under_half": collapsed}


def fmt_kon(k):
    tick, v, r = k
    return (f"{tick:04X} v{v:02d} start={r[3]:04X} rep={r[7]:04X} pitch={r[2]:04X} "
            f"adsr={r[4]:04X}/{r[5]:04X} vol={r[0]:04X}/{r[1]:04X}")


def diff(a, b, limit=40):
    ka, kb = key_ons(a), key_ons(b)
    sa = [k[2][3] for k in ka]
    sb = [k[2][3] for k in kb]
    sm = difflib.SequenceMatcher(a=sa, b=sb, autojunk=False)
    print(f"key-ons: ours {len(ka)}, reference {len(kb)}, "
          f"start-address sequence match {sm.ratio():.3f}")
    shown = 0
    field_diffs = {}
    pairs = []
    for op, i1, i2, j1, j2 in sm.get_opcodes():
        if op == "equal":
            for i, j in zip(range(i1, i2), range(j1, j2)):
                pairs.append((i, j))
                ra, rb = ka[i][2], kb[j][2]
                if ka[i][1] != kb[j][1]:
                    field_diffs["voice"] = field_diffs.get("voice", 0) + 1
                for n, name in ((2, "pitch"), (4, "adsr1"), (5, "adsr2"), (7, "repeat")):
                    if ra[n] != rb[n]:
                        field_diffs[name] = field_diffs.get(name, 0) + 1
            continue
        if shown < limit:
            print(f"-- {op}")
            for i in range(i1, min(i2, i1 + 6)):
                print("  ours ", fmt_kon(ka[i]))
            for j in range(j1, min(j2, j1 + 6)):
                print("  ref  ", fmt_kon(kb[j]))
            shown += 1
    print(f"matched key-ons: {len(pairs)}")
    print("register differences on matched key-ons:", field_diffs or "none")
    # Timing: the gap (in driver ticks) between consecutive matched key-ons.
    off = {}
    for (i0, j0), (i1, j1) in zip(pairs, pairs[1:]):
        d = ((ka[i1][0] - ka[i0][0]) & 0xFFFF) - ((kb[j1][0] - kb[j0][0]) & 0xFFFF)
        off[d] = off.get(d, 0) + 1
    print("key-on spacing, ours minus reference (ticks: count):",
          dict(sorted(off.items())) or "none")


def ds_record(args):
    """Reference stream from DuckStation: write watchpoints (GDB Z2) on every
    voice register and KON/KOFF..EON; at each stop the store at the stopped
    pc is decoded for the value. Reads aren't recorded. Emulation pauses at
    each stop, so this runs slower than real time but keeps guest timing."""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import ds_ref  # noqa: E402
    import shutil
    import subprocess

    backup = ds_ref.DS_INI + ".itinerant-backup"
    shutil.copyfile(ds_ref.DS_INI, backup)
    proc = None
    watch = [0x1F801C00 + o for o in range(0, 0x180, 2)] + \
            [0x1F801C00 + o for o in range(0x188, 0x19C, 2)]
    try:
        text = open(ds_ref.DS_INI, encoding="utf-8").read()
        for sec, key, val in (("Debug", "EnableGDBServer", "true"),
                              ("Debug", "GDBServerPort", str(args.port)),
                              ("Main", "EmulationSpeed", "1"),
                              ("Main", "ConfirmPowerOff", "false")):
            text = ds_ref.set_ini(text, sec, key, val)
        open(ds_ref.DS_INI, "w", encoding="utf-8", newline="").write(text)
        proc = subprocess.Popen([ds_ref.DS_EXE, "-batch", "-nofullscreen", "--",
                                 os.path.abspath(args.cue)])
        deadline = time.time() + args.timeout
        a, v = (int(x, 16) for x in args.when.split("="))
        while True:
            g = ds_ref.connect(args.port, deadline)
            word = int.from_bytes(g.read(a, 2), "little")
            if word == v:
                break
            g.close()
            if time.time() > deadline:
                sys.exit("condition never held")
            time.sleep(1.0)
        if args.audio:
            # The reference's sound: the default output device's loopback
            # (soundcard package), so nothing else should be playing.
            import soundcard
            import wave
            g.close()  # resumes emulation
            spk = soundcard.default_speaker()
            mic = soundcard.get_microphone(spk.name, include_loopback=True)
            with mic.recorder(samplerate=44100, channels=2) as rec:
                data = rec.record(numframes=int(44100 * args.audio))
            pcm = bytearray()
            for l, r in data:
                for x in (l, r):
                    pcm += int(max(-1.0, min(1.0, x)) * 32767).to_bytes(2, "little", signed=True)
            with wave.open(args.out, "wb") as w:
                w.setnchannels(2)
                w.setsampwidth(2)
                w.setframerate(44100)
                w.writeframes(bytes(pcm))
            print(f"{args.audio:.0f} s of loopback audio -> {args.out}")
            return
        g.s.settimeout(60)
        for w in watch:
            g.cmd(f"Z2,{w:x},2")
        insn_cache = {}
        start_tick = None
        n = 0
        with open(args.out, "w") as f:
            def insn(a):
                if a not in insn_cache:
                    insn_cache[a] = int.from_bytes(g.read(a, 4), "little")
                return insn_cache[a]

            def candidates(pc):
                # The stop comes after the store: at pc-4, or, for a store in
                # a delay slot, at the jump's target. A setter's `jr ra; sh`
                # returns to pc with `jal` at pc-8; else scan back a little.
                yield pc - 4
                j = insn(pc - 8)
                if j >> 26 == 3:
                    t = (pc & 0xF0000000) | ((j & 0x03FFFFFF) << 2)
                    for k in range(96):
                        if insn(t + 4 * k) == 0x03E00008:
                            yield t + 4 * k + 4
                            break
                for k in range(2, 40):
                    yield pc - 4 * k

            while True:
                reply = g.cmd("c")
                if "watch:" not in reply:
                    continue
                watch_addr = int(reply.split("watch:")[1].split(";")[0], 16) & 0x1FFFFFFF
                regs = g.cmd("g")
                words = [int.from_bytes(bytes.fromhex(regs[i:i + 8]), "little")
                         if "x" not in regs[i:i + 8] else 0 for i in range(0, 38 * 8, 8)]
                gpr, pc = words[:32], words[37]
                found = None
                for cand in candidates(pc):
                    ins = insn(cand)
                    op = ins >> 26
                    if op in (0x29, 0x2B):  # sh, sw
                        base, rt = (ins >> 21) & 31, (ins >> 16) & 31
                        imm = ((ins & 0xFFFF) ^ 0x8000) - 0x8000
                        if (gpr[base] + imm) & 0x1FFFFFFF == watch_addr:
                            found = (op, rt)
                            break
                if not found:
                    f.write(f"# pc={pc:08X} watch={watch_addr:08X}: store not found\n")
                    continue
                op, rt = found
                addr = watch_addr
                val = gpr[rt]
                tick = int.from_bytes(g.read(0x8002F54C, 2), "little")
                if start_tick is None:
                    start_tick = tick
                halves = [(addr, val & 0xFFFF)] + ([(addr + 2, val >> 16)] if op == 0x2B else [])
                for ad, hv in halves:
                    if 0x1F801C00 <= ad < 0x1F801E00:
                        f.write(f"{tick:04X} W {ad - 0x1F801C00:03X} {hv:04X} {pc:08X}\n")
                    else:
                        f.write(f"# pc={pc:08X} store to {ad:08X}\n")
                n += 1
                if ((tick - start_tick) & 0xFFFF) >= args.ticks:
                    break
        for w in watch:
            g.cmd(f"z2,{w:x},2")
        g.close()
        print(f"{n} writes over {args.ticks} ticks -> {args.out}")
    finally:
        if proc and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                proc.kill()
        shutil.copyfile(backup, ds_ref.DS_INI)
        os.remove(backup)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("stats")
    s.add_argument("trace")
    tm = sub.add_parser("timing")
    tm.add_argument("trace")
    k = sub.add_parser("kons")
    k.add_argument("trace")
    d = sub.add_parser("diff")
    d.add_argument("ours")
    d.add_argument("reference")
    r = sub.add_parser("ds")
    r.add_argument("--cue", required=True)
    r.add_argument("--out", required=True)
    r.add_argument("--when", default="0x800F1BF8=0x0101",
                   help="ADDR=VALUE (u16) before recording (default: the opening cutscene's room)")
    r.add_argument("--ticks", type=int, default=240 * 30, help="driver ticks to record (240/s)")
    r.add_argument("--audio", type=float, default=0,
                   help="instead: record this many seconds of the default output's loopback "
                        "to --out (a .wav; needs `pip install soundcard`)")
    r.add_argument("--port", type=int, default=2345)
    r.add_argument("--timeout", type=float, default=900)
    a = ap.parse_args()
    if a.cmd == "stats":
        for key, val in stats(read_trace(a.trace)).items():
            print(f"{key}: {val}")
    elif a.cmd == "timing":
        for key, val in timing(read_trace(a.trace)).items():
            print(f"{key}: {val}")
    elif a.cmd == "kons":
        for kk in key_ons(read_trace(a.trace)):
            print(fmt_kon(kk))
    elif a.cmd == "diff":
        diff(read_trace(a.ours), read_trace(a.reference))
    elif a.cmd == "ds":
        ds_record(a)


if __name__ == "__main__":
    main()
