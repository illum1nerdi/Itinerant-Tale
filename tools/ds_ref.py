#!/usr/bin/env python3
"""Ground-truth RAM captures from DuckStation through its GDB server.

Runs the user's installed DuckStation on the user's disc, polls guest memory
over the GDB remote protocol (connecting pauses the emulator, disconnecting
resumes it), and once a condition holds, writes main RAM and the scratchpad
every --every seconds to --out as ram_<n>.bin / scratch_<n>.bin. These are
game data: --out must be an ignored folder (runs/ or a temp dir).

DuckStation has no per-run settings file, so its settings.ini is backed up,
the GDB server (and optionally unlimited speed) enabled for the run, and the
backup restored afterwards, also on Ctrl+C or errors.

With --trace-at, it instead sets breakpoints once the condition holds and
writes trace.txt: pc, the 32 GPRs and the 64 GTE registers (data, then
control) at each of --hits stops; --trace-arm first runs to one address (a
frame start) so the trace begins at a known point.

Examples (the opening cutscene = the title screen's attract demo; its room is
loaded and visible when u16 0x800F1BF8 is 0x0101):
  python -I tools/ds_ref.py --cue "ISO/Vagrant Story (USA).cue" \
      --when 0x800F1BF8=0x0101 --count 20 --every 1.0 --out runs/ds-cutscene
  python -I tools/ds_ref.py --cue "ISO/Vagrant Story (USA).cue" \
      --when 0x800F1BF8=0x0101 --trace-arm 0x8009723C \
      --trace-at 0x8009723C,0x80097388 --hits 500 --out runs/ds-trace
"""

import argparse
import os
import shutil
import socket
import subprocess
import sys
import time

DS_DIR = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Programs", "DuckStation")
DS_EXE = os.path.join(DS_DIR, "duckstation-qt-x64-ReleaseLTCG.exe")
DS_INI = os.path.join(os.environ.get("LOCALAPPDATA", ""), "DuckStation", "settings.ini")


def set_ini(text, section, key, value):
    """Set key = value in [section] of an INI text (adds either if missing)."""
    lines = text.splitlines()
    out, in_sec, done, seen_sec = [], False, False, False
    for line in lines:
        s = line.strip()
        if s.startswith("[") and s.endswith("]"):
            if in_sec and not done:
                out.append(f"{key} = {value}")
                done = True
            in_sec = s[1:-1] == section
            seen_sec = seen_sec or in_sec
        elif in_sec and s.split("=")[0].strip() == key:
            out.append(f"{key} = {value}")
            done = True
            continue
        out.append(line)
    if not done:
        if not seen_sec:
            out.append(f"[{section}]")
        out.append(f"{key} = {value}")
    return "\n".join(out) + "\n"


class Gdb:
    """Minimal GDB remote client: connect (pauses), read memory, close (resumes)."""

    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.buf = b""

    def close(self):
        self.s.close()

    def _recv_packet(self):
        while True:
            i = self.buf.find(b"$")
            j = self.buf.find(b"#", i + 1) if i >= 0 else -1
            if i >= 0 and j >= 0 and len(self.buf) >= j + 3:
                body = self.buf[i + 1:j]
                self.buf = self.buf[j + 3:]
                self.s.sendall(b"+")
                return body.decode("latin-1")
            chunk = self.s.recv(65536)
            if not chunk:
                raise ConnectionError("gdb server closed")
            self.buf += chunk

    def cmd(self, body):
        data = body.encode("latin-1")
        self.s.sendall(b"$" + data + b"#" + f"{sum(data) & 0xFF:02x}".encode())
        return self._recv_packet()

    def read(self, addr, size):
        out = bytearray()
        while size:
            n = min(size, 4096)
            r = self.cmd(f"m{addr:x},{n:x}")
            if r.startswith("E") or len(r) != n * 2:
                raise IOError(f"read 0x{addr:08X}+{n}: {r[:20]}")
            out += bytes.fromhex(r)
            addr += n
            size -= n
        return bytes(out)


GTE_FIRST = 73  # DuckStation: GTE registers follow its 73 MIPS registers


def trace(g, arm, points, hits, out, mem=None):
    """Break once at `arm` (to align on a frame), then record `hits` stops at
    any of `points`: pc, GPRs and the 64 GTE registers (data 0-31, control
    32-63), one line each. Leaves no breakpoints behind."""
    g.s.settimeout(120)
    g.cmd("qXfer:features:read:target.xml:0,ffff")  # enables GTE registers in 'g'
    if arm is not None:
        g.cmd(f"Z0,{arm:x},4")
        g.cmd("c")
        g.cmd(f"z0,{arm:x},4")
    for p in points:
        g.cmd(f"Z0,{p:x},4")
    with open(out, "w") as f:
        for k in range(hits):
            g.cmd("c")
            regs = g.cmd("g")
            words = [int.from_bytes(bytes.fromhex(regs[i:i + 8]), "little") if "x" not in regs[i:i + 8] else 0
                     for i in range(0, len(regs), 8)]
            gpr, pc = words[:32], words[37]
            gte = words[GTE_FIRST:GTE_FIRST + 64]
            extra = ""
            if mem is not None:
                extra = f" mem={int.from_bytes(g.read(mem, 4), 'little'):08X}"
            f.write(f"hit {k} pc={pc:08X}{extra} gpr={' '.join(f'{w:08X}' for w in gpr)} "
                    f"gte={' '.join(f'{w:08X}' for w in gte)}\n")
    for p in points:
        g.cmd(f"z0,{p:x},4")


def connect(port, deadline):
    while time.time() < deadline:
        try:
            return Gdb(port)
        except OSError:
            time.sleep(0.5)
    raise TimeoutError("no GDB server")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cue", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--when", default="", help="ADDR=VALUE (16-bit compare) before capturing")
    ap.add_argument("--count", type=int, default=10)
    ap.add_argument("--every", type=float, default=1.0, help="seconds between captures")
    ap.add_argument("--poll", type=float, default=1.0, help="seconds between condition polls")
    ap.add_argument("--timeout", type=float, default=900)
    ap.add_argument("--port", type=int, default=2345)
    ap.add_argument("--speed", default="1", help="EmulationSpeed for the run (0 = unlimited)")
    ap.add_argument("--trace-arm", default="", help="break here once before tracing (frame start)")
    ap.add_argument("--trace-at", default="", help="comma-separated breakpoints to record")
    ap.add_argument("--hits", type=int, default=40, help="trace stops to record")
    ap.add_argument("--trace-mem", default="",
                    help="also record this RAM word at each stop (e.g. libetc's VBlank "
                         "count 0x80032114, for frame pacing)")
    args = ap.parse_args()

    if not os.path.exists(DS_EXE):
        sys.exit(f"DuckStation not found at {DS_EXE}")
    os.makedirs(args.out, exist_ok=True)
    backup = DS_INI + ".itinerant-backup"
    shutil.copyfile(DS_INI, backup)
    proc = None
    try:
        text = open(DS_INI, encoding="utf-8").read()
        text = set_ini(text, "Debug", "EnableGDBServer", "true")
        text = set_ini(text, "Debug", "GDBServerPort", str(args.port))
        text = set_ini(text, "Main", "EmulationSpeed", args.speed)
        text = set_ini(text, "Main", "ConfirmPowerOff", "false")
        open(DS_INI, "w", encoding="utf-8", newline="").write(text)

        proc = subprocess.Popen([DS_EXE, "-batch", "-nofullscreen", "--", os.path.abspath(args.cue)])
        deadline = time.time() + args.timeout
        cond = None
        if args.when:
            a, v = args.when.split("=")
            cond = (int(a, 16), int(v, 16))
        start = time.time()
        taken, next_at = 0, 0.0
        ok_once = False
        while time.time() < deadline and taken < args.count:
            g = connect(args.port, deadline)
            try:
                ok = True
                if cond:
                    word = int.from_bytes(g.read(cond[0], 2), "little")
                    if taken == 0 and not ok_once:
                        print(f"poll {time.time() - start:.0f}s: 0x{cond[0]:08X} = 0x{word:04X}", flush=True)
                    ok = word == cond[1]
                    ok_once = ok_once or ok
                if ok and args.trace_at:
                    trace(g, int(args.trace_arm, 16) if args.trace_arm else None,
                          [int(x, 16) for x in args.trace_at.split(",")], args.hits,
                          os.path.join(args.out, "trace.txt"),
                          int(args.trace_mem, 16) if args.trace_mem else None)
                    print("trace written", flush=True)
                    break
                if ok and time.time() >= next_at:
                    ram = g.read(0x80000000, 2 * 1024 * 1024)
                    scratch = g.read(0x1F800000, 1024)
                    t = time.time() - start
                    with open(os.path.join(args.out, f"ram_{taken:03}.bin"), "wb") as f:
                        f.write(ram)
                    with open(os.path.join(args.out, f"scratch_{taken:03}.bin"), "wb") as f:
                        f.write(scratch)
                    print(f"capture {taken} at {t:.1f}s", flush=True)
                    taken += 1
                    next_at = time.time() + args.every
            finally:
                g.close()
            time.sleep(args.poll if taken == 0 else min(args.poll, args.every))
        if taken < args.count:
            print(f"timed out with {taken} captures", file=sys.stderr)
    finally:
        if proc and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(10)
            except subprocess.TimeoutExpired:
                proc.kill()
        shutil.copyfile(backup, DS_INI)
        os.remove(backup)
        print("settings.ini restored")


if __name__ == "__main__":
    main()
