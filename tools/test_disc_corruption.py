"""End-to-end check that a corrupted disc image is reported with the right
file names.

Copies the user's raw BIN image into a temp dir, flips a byte inside two
files (picked by name from the image's ISO 9660 tree), runs `ps1disc verify`
and asserts the report says "differs in 2 files" naming exactly those two.
The copy is deleted afterwards.  Skipped when no disc image or no ps1disc
binary is present (CI has neither).

    python -I -m unittest tools.test_disc_corruption      (or pytest)

Env: IT_DISC_IMAGE=<raw .bin>  IT_PS1DISC=<ps1disc.exe>
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SECTOR = 2352
DATA_OFFSET = 24  # sync(12) + header(4) + subheader(8): first user byte
DB = ROOT / "configs" / "vagrant_story_dumps.toml"


def find_image():
    env = os.environ.get("IT_DISC_IMAGE")
    if env:
        return Path(env) if Path(env).is_file() else None
    for d in (ROOT / "ISO",):
        for p in sorted(d.glob("*(USA)*.bin")) if d.is_dir() else []:
            if p.stat().st_size % SECTOR == 0:
                return p
    return None


def find_tool():
    env = os.environ.get("IT_PS1DISC")
    cands = [Path(env)] if env else []
    for b in ("build/game", "build/tests", "build/tools"):
        cands.append(ROOT / b / "ps1recomp" / "ps1Runtime" / "ps1disc.exe")
        cands.append(ROOT / b / "ps1Runtime" / "ps1disc.exe")
        cands.append(ROOT / b / "ps1recomp" / "ps1Runtime" / "ps1disc")
    for c in cands:
        if c.is_file():
            return c
    return None


def run_tool(tool, *args):
    env = dict(os.environ)
    env["PATH"] = r"C:\msys64\mingw64\bin" + os.pathsep + env.get("PATH", "")
    return subprocess.run([str(tool), *map(str, args)], capture_output=True, text=True,
                          env=env, timeout=600)


@unittest.skipUnless(find_image() and find_tool() and DB.is_file(),
                     "needs a raw BIN disc image and a built ps1disc")
class CorruptedImage(unittest.TestCase):
    def test_names_the_damaged_files(self):
        image, tool = find_image(), find_tool()
        ls = run_tool(tool, "ls", image).stdout.splitlines()
        files = []
        for line in ls:
            m = re.match(r"\s*(\d+)\s+(\d+)\s+(\S+)$", line)
            if m and int(m[2]) >= 1:
                files.append((m[3], int(m[1])))
        files.sort()
        # two files from different directories
        a = next(f for f in files if "/" in f[0])
        b = next(f for f in files if f[0].split("/")[0] != a[0].split("/")[0])
        victims = [a, b]

        tmp = Path(tempfile.mkdtemp(prefix="corrupt_", dir=ROOT / "runs"
                                    if (ROOT / "runs").is_dir() else None))
        try:
            copy = tmp / "damaged.bin"
            shutil.copyfile(image, copy)
            with open(copy, "r+b") as f:
                for _name, lba in victims:
                    f.seek(lba * SECTOR + DATA_OFFSET + 100)
                    byte = f.read(1)
                    f.seek(-1, 1)
                    f.write(bytes([byte[0] ^ 0xFF]))
            r = run_tool(tool, "verify", copy, "--db", DB)
            out = r.stdout
            print(out)
            self.assertEqual(r.returncode, 1, out)
            m = re.search(r"differs in (\d+) files?: (.*?)(?: \(likely|$)", out, re.M)
            self.assertIsNotNone(m, out)
            self.assertEqual(int(m[1]), 2, out)
            self.assertEqual(sorted(x.strip() for x in m[2].split(",")),
                             sorted(n for n, _ in victims), out)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
        self.assertFalse(tmp.exists())


if __name__ == "__main__":
    unittest.main()
