#!/usr/bin/env python3
"""Keep copyrighted game data out of git.

This repository is public. Nothing from the Vagrant Story disc, and nothing
derived from it (extracted files, recompiled code, ripped or converted
assets), may ever be committed. This script runs from .githooks/ on every
commit and push, and from CI, and rejects anything that looks like game data.

Checks (every mode except where noted):
  paths        ISO/, DISC/ (all but its instructions), extracted/,
               external/, memcards/, bug_reports/,
               game_assets/, build*/,
               and generated/ (only generated/*.toml metadata is allowed)
  extensions   disc images, memory-card saves, executables, and (local only)
               every file extension that appears on the game disc
  magic        PS-X EXE headers, CD-ROM sector sync, ISO 9660 volumes, GPU
               input recordings (PS1_GPU_RECORD: the game's textures)
  recomp       C/C++ emitted by ps1Recomp (the translated game code)
  fingerprint  (local only) every 2048/2352-byte sector of the disc image
               and every file under ISO/ and extracted/ is hashed into
               .git/game-guard/. A file that contains any of those sectors
               (sector-aligned) or is byte-identical to a game file is
               rejected, so renaming or truncating a file won't get it past
  binary       binary files may only live under assets/
  assets       every file under assets/ needs a provenance entry in
               assets/MANIFEST.toml (see assets/README.md)
  size         nothing over 5 MB

Usage:
  guard_game_data.py staged           pre-commit: check the index
  guard_game_data.py pre-push         pre-push: check every outgoing commit
  guard_game_data.py tree [REV]       audit a whole tree (CI); default HEAD
  guard_game_data.py index [--force]  (re)build local fingerprints
"""
import bisect
import hashlib
import json
import os
import re
import subprocess
import sys
from array import array
from pathlib import Path

MAX_SIZE = 5 * 1024 * 1024
SECTOR_RAW = 2352
SECTOR_USER = 2048
USER_OFF = 24          # 12 sync + 4 header + 8 subheader (Mode 2 Form 1)
MIN_WHOLE = 16         # don't fingerprint tiny files (empty, "\n", ...)
WHOLE_MAX = 4 * 1024 * 1024

BLOCKED_PATHS = [
    (r"^ISO/", "game disc folder"),
    (r"^DISC/(?!disc image goes here\.txt$)", "the player's disc folder (only its instructions are tracked)"),
    (r"(^|/)extracted/", "files extracted from the disc"),
    (r"^external/", "upstream reference clone"),
    (r"^memcards/", "memory-card saves"),
    (r"(^|/)bug_?reports/", "gameplay bug reports (RAM, VRAM, screenshots, saves)"),
    (r"(^|/)last_played(\.prev)?\.log$", "last-played runtime logs (local paths, game state)"),
    (r"(^|/)crashes/crash_[^/]*\.log$", "crash logs (local paths, game state)"),
    (r"^game_assets/", "UI assets built from the user's disc at runtime"),
    (r"^build[^/]*/", "build output"),
    (r"^generated/(?!.*\.toml$)", "recompiler output (only generated/*.toml metadata may be committed)"),
]
BLOCKED_EXTS = {
    # disc images
    ".bin", ".cue", ".iso", ".img", ".ecm", ".chd", ".pbp", ".mdf", ".mds", ".cso", ".ciso", ".zso",
    ".ccd", ".sub", ".nrg", ".cdi", ".toc",
    # memory cards / saves
    ".mcr", ".mcd", ".gme", ".vmp", ".psv", ".srm",
    # executables
    ".exe", ".dll", ".psx", ".psexe",
    # GPU input recordings (PS1_GPU_RECORD, tools/gpu_replay.cpp)
    ".gpurec",
}
# Extensions found on the disc that are also ordinary source/doc types.
SAFE_EXTS = {".txt", ".md", ".toml", ".json", ".c", ".h", ".cpp", ".py", ".cnf"}
BINARY_OK = (r"^assets/",)
RECOMP_EXTS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".inc"}
ASSET_EXEMPT = {"assets/README.md", "assets/MANIFEST.toml"}
ASSET_ORIGINS = {
    "original": ["author"],
    "ai-generated": ["tool", "prompt", "no_game_input"],
}
ASSET_REQUIRED = ["path", "origin", "license", "created", "description"]

CD_SYNC = b"\x00" + b"\xff" * 10 + b"\x00"
# The start of a GPU input recording (gpu.h kGpuRecordMagic): every GP0 word
# of a game run, uploads included, so the game's textures and screens.
GPU_RECORD_MAGIC = b"PS1GPUREC1"


def git(*args, check=True):
    return subprocess.run(["git", *args], cwd=ROOT, capture_output=True, check=check).stdout


ROOT = Path(subprocess.run(["git", "rev-parse", "--show-toplevel"], capture_output=True,
                           check=True, text=True).stdout.strip())
GUARD_DIR = (ROOT / git("rev-parse", "--git-common-dir").decode().strip()).resolve() / "game-guard"
sys.path.insert(0, str(Path(__file__).resolve().parent))


def chunk_hash(b):
    return int.from_bytes(hashlib.blake2b(b, digest_size=8).digest(), "little")


def whole_hashes(data):
    """sha256 of the data, plus its LF-normalized form (git's autocrlf rewrites
    CRLF text on commit, which would otherwise dodge a byte-exact match)."""
    out = {hashlib.sha256(data).hexdigest()}
    if b"\r\n" in data:
        out.add(hashlib.sha256(data.replace(b"\r\n", b"\n")).hexdigest())
    return out


def trivial(b):
    return b.count(b[:1]) == len(b)


# --------------------------------------------------------------------------
# Fingerprint index (local only, stored inside .git so it can't be committed)

def _sources():
    out = []
    for top in ("ISO", "extracted"):
        d = ROOT / top
        if d.is_dir():
            out += [p for p in d.rglob("*") if p.is_file()]
    # The disc image a player dropped into DISC/ (not its instructions).
    d = ROOT / "DISC"
    if d.is_dir():
        out += [p for p in d.rglob("*") if p.is_file() and p.suffix.lower() in BLOCKED_EXTS]
    return sorted(out)


def _index_source(path):
    sectors, wholes, exts = array("Q"), set(), set()
    size = path.stat().st_size
    with open(path, "rb") as f:
        is_disc = size % SECTOR_RAW == 0 and f.read(len(CD_SYNC)) == CD_SYNC
        f.seek(0)
        if is_disc:
            while True:
                block = f.read(SECTOR_RAW * 1024)
                if not block:
                    break
                for o in range(0, len(block) - SECTOR_RAW + 1, SECTOR_RAW):
                    s = block[o:o + SECTOR_RAW]
                    if not trivial(s):
                        sectors.append(chunk_hash(s))
                    u = s[USER_OFF:USER_OFF + SECTOR_USER]
                    if not trivial(u):
                        sectors.append(chunk_hash(u))
            try:
                from extract_disc import list_files, read_user
                for name, lba, fsize in list_files(f):
                    ext = os.path.splitext(name)[1]
                    if ext and re.search("[A-Za-z]", ext) and ext.lower() not in SAFE_EXTS:
                        exts.add(ext)
                    if MIN_WHOLE <= fsize <= WHOLE_MAX:
                        data = read_user(f, lba, (fsize + SECTOR_USER - 1) // SECTOR_USER)[:fsize]
                        wholes |= whole_hashes(data)
            except (SystemExit, Exception) as e:  # not ISO 9660: sectors still indexed
                print(f"guard: note: couldn't list files in {path.name}: {e}", file=sys.stderr)
        else:
            if MIN_WHOLE <= size <= WHOLE_MAX:
                wholes |= whole_hashes(f.read())
                f.seek(0)
            while True:
                block = f.read(SECTOR_USER * 512)
                if not block:
                    break
                for o in range(0, len(block) - SECTOR_USER + 1, SECTOR_USER):
                    c = block[o:o + SECTOR_USER]
                    if not trivial(c):
                        sectors.append(chunk_hash(c))
    return sectors, wholes, exts


def build_index(force=False, quiet=False):
    """Fingerprint ISO/ and extracted/. Per-file caches are kept even after the
    source file is deleted, so the index only ever grows."""
    srcdir = GUARD_DIR / "src"
    srcdir.mkdir(parents=True, exist_ok=True)
    changed = False
    todo = []
    for p in _sources():
        rel = p.relative_to(ROOT).as_posix()
        key = hashlib.sha1(rel.encode()).hexdigest()
        st = p.stat()
        meta_p = srcdir / f"{key}.json"
        if not force and meta_p.exists():
            m = json.loads(meta_p.read_text())
            if m["size"] == st.st_size and m["mtime_ns"] == st.st_mtime_ns:
                continue
        todo.append((p, rel, key, st, meta_p))
    if todo and not quiet:
        print(f"guard: fingerprinting {len(todo)} new/changed game file(s) ...", file=sys.stderr)
    for p, rel, key, st, meta_p in todo:
        sectors, wholes, exts = _index_source(p)
        (srcdir / f"{key}.bin").write_bytes(sectors.tobytes())
        meta_p.write_text(json.dumps({"rel": rel, "size": st.st_size, "mtime_ns": st.st_mtime_ns,
                                      "wholes": sorted(wholes), "exts": sorted(exts)}))
        changed = True
    merged = GUARD_DIR / "sectors.bin"
    if changed or force or not merged.exists():
        allsec, wholes, exts = set(), set(), set()
        for meta_p in srcdir.glob("*.json"):
            m = json.loads(meta_p.read_text())
            a = array("Q")
            a.frombytes(meta_p.with_suffix(".bin").read_bytes())
            allsec.update(a)
            wholes.update(m["wholes"])
            exts.update(m["exts"])
        merged.write_bytes(array("Q", sorted(allsec)).tobytes())
        (GUARD_DIR / "index.json").write_text(json.dumps({"wholes": sorted(wholes), "exts": sorted(exts)}))


class Fingerprints:
    def __init__(self):
        self.ok = False
        self.sectors, self.wholes, self.exts = array("Q"), set(), set()
        if _sources():
            build_index()
        merged = GUARD_DIR / "sectors.bin"
        if merged.exists():
            self.sectors.frombytes(merged.read_bytes())
            idx = json.loads((GUARD_DIR / "index.json").read_text())
            self.wholes, self.exts = set(idx["wholes"]), set(idx["exts"])
            self.ok = len(self.sectors) > 0

    def _has(self, h):
        i = bisect.bisect_left(self.sectors, h)
        return i < len(self.sectors) and self.sectors[i] == h

    def match(self, data):
        if len(data) >= MIN_WHOLE and whole_hashes(data) & self.wholes:
            return "byte-identical to a file on the game disc"
        for size in (SECTOR_USER, SECTOR_RAW):
            for o in range(0, len(data) - size + 1, size):
                c = data[o:o + size]
                if not trivial(c) and self._has(chunk_hash(c)):
                    return f"contains a sector of the game disc (offset {o:#x})"
        return None


# --------------------------------------------------------------------------
# Per-file checks

def check_file(path, data, fp):
    why = []
    for rx, desc in BLOCKED_PATHS:
        if re.search(rx, path, re.I):
            why.append(f"path is in a never-commit location ({desc})")
            break
    ext = os.path.splitext(path)[1]
    if ext.lower() in BLOCKED_EXTS:
        why.append(f"'{ext}' files are never committed (disc images, saves, executables)")
    elif fp and ext in fp.exts:
        why.append(f"'{ext}' is a Vagrant Story data-file extension")
    if len(data) > MAX_SIZE:
        why.append(f"larger than {MAX_SIZE // 2**20} MB")
    if data.startswith(b"PS-X EXE"):
        why.append("is a PlayStation executable")
    if data.startswith(GPU_RECORD_MAGIC):
        why.append("is a GPU input recording (PS1_GPU_RECORD): it holds the game's textures")
    if data.startswith(CD_SYNC) or data[0x8001:0x8006] == b"CD001" or data[0x9319:0x931E] == b"CD001":
        why.append("is a CD-ROM / ISO 9660 image")
    if ext.lower() in RECOMP_EXTS:
        if b"Generated by ps1Recomp" in data[:256] or (
                not path.startswith("ps1recomp/") and data.count(b"recomp_context* ctx)") > 200):
            why.append("is recompiled game code (ps1Recomp output)")
    if b"\0" in data[:8000] and not any(re.match(rx, path) for rx in BINARY_OK):
        why.append("binary file outside assets/ (put original assets in assets/ with a MANIFEST.toml entry)")
    if fp and fp.ok:
        m = fp.match(data)
        if m:
            why.append(m)
    return why


def check_assets(all_paths, manifest_bytes):
    files = {p for p in all_paths if p.startswith("assets/") and p not in ASSET_EXEMPT}
    if not files:
        return []
    if manifest_bytes is None:
        return [("assets/MANIFEST.toml", ["missing: every file under assets/ needs a provenance entry"])]
    import tomllib
    try:
        man = tomllib.loads(manifest_bytes.decode("utf-8"))
    except Exception as e:
        return [("assets/MANIFEST.toml", [f"not valid TOML: {e}"])]
    errors, listed = [], set()
    for i, a in enumerate(man.get("asset", [])):
        p = f"assets/{a.get('path', '')}"
        listed.add(p)
        missing = [k for k in ASSET_REQUIRED if not a.get(k)]
        origin = a.get("origin")
        if origin not in ASSET_ORIGINS:
            errors.append((p, [f"origin must be one of {sorted(ASSET_ORIGINS)}, got {origin!r}"]))
            continue
        missing += [k for k in ASSET_ORIGINS[origin] if a.get(k) in (None, "")]
        if missing:
            errors.append((p, [f"MANIFEST.toml entry #{i + 1} missing: {', '.join(missing)}"]))
        if origin == "ai-generated" and a.get("no_game_input") is not True:
            errors.append((p, ["ai-generated assets must set no_game_input = true "
                               "(no Vagrant Story art used as input, reference or img2img source)"]))
    for p in sorted(files - listed):
        errors.append((p, ["not listed in assets/MANIFEST.toml"]))
    return errors


# --------------------------------------------------------------------------
# Git plumbing

class BlobReader:
    def __init__(self):
        self.p = subprocess.Popen(["git", "cat-file", "--batch"], cwd=ROOT,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def read(self, sha):
        self.p.stdin.write(sha.encode() + b"\n")
        self.p.stdin.flush()
        header = self.p.stdout.readline().split()
        if len(header) < 3:
            return b""
        data = self.p.stdout.read(int(header[2]))
        self.p.stdout.read(1)
        return data


def parse_raw(out):
    """Parse `--raw -z --no-abbrev` diff output into (path, sha) for blobs."""
    toks = out.split(b"\0")
    res, i = [], 0
    while i < len(toks) - 1:
        meta = toks[i].decode()
        if not meta.startswith(":"):
            i += 1
            continue
        mode, sha = meta.split()[1], meta.split()[3]
        path = toks[i + 1].decode("utf-8", "replace")
        i += 2
        if mode != "160000" and set(sha) != {"0"}:
            res.append((path, sha))
    return res


def ls_tree(rev):
    res = []
    for ent in git("ls-tree", "-r", "-z", "--full-tree", rev).split(b"\0"):
        if not ent:
            continue
        meta, path = ent.split(b"\t", 1)
        mode, typ, sha = meta.decode().split()
        if typ == "blob":
            res.append((path.decode("utf-8", "replace"), sha))
    return res


def show(spec):
    r = subprocess.run(["git", "show", spec], cwd=ROOT, capture_output=True)
    return r.stdout if r.returncode == 0 else None


def run(entries, all_paths, manifest, fp):
    reader = BlobReader()
    failures = []
    seen = set()
    for path, sha in entries:
        if (path, sha) in seen:
            continue
        seen.add((path, sha))
        why = check_file(path, reader.read(sha), fp)
        if why:
            failures.append((path, why))
    failures += check_assets(all_paths, manifest)
    return failures


def report(failures, mode, fp):
    if fp is not None and not fp.ok and mode != "tree":
        print("guard: warning: no disc image in ISO/ and no saved fingerprints; "
              "content fingerprinting skipped", file=sys.stderr)
    if not failures:
        return 0
    print("\n" + "=" * 72, file=sys.stderr)
    print(f" BLOCKED ({mode}): copyrighted game data must never reach GitHub", file=sys.stderr)
    print("=" * 72, file=sys.stderr)
    for path, why in failures:
        print(f"\n  {path}", file=sys.stderr)
        for w in why:
            print(f"    - {w}", file=sys.stderr)
    print("\nUnstage these files (git restore --staged <path>) and add them to .gitignore "
          "if needed.\nIf a file is your own original work, see assets/README.md.\n", file=sys.stderr)
    return 1


def main(argv):
    mode = argv[1] if len(argv) > 1 else "staged"
    if mode == "index":
        build_index(force="--force" in argv)
        fp = Fingerprints()
        print(f"guard: {len(fp.sectors)} sector fingerprints, {len(fp.wholes)} file hashes, "
              f"{len(fp.exts)} disc extensions in {GUARD_DIR}")
        return 0
    if mode == "staged":
        fp = Fingerprints()
        entries = parse_raw(git("diff", "--cached", "--raw", "-z", "--no-abbrev",
                                "--no-renames", "--diff-filter=ACM"))
        all_paths = [p for p in git("ls-files", "-z").decode("utf-8", "replace").split("\0") if p]
        return report(run(entries, all_paths, show(":assets/MANIFEST.toml"), fp), mode, fp)
    if mode == "pre-push":
        fp = Fingerprints()
        failures = []
        for line in sys.stdin.read().splitlines():
            parts = line.split()
            if len(parts) != 4 or set(parts[1]) == {"0"}:
                continue
            local_sha = parts[1]
            commits = git("rev-list", local_sha, "--not", "--remotes").decode().split()
            entries = []
            for c in commits:
                entries += parse_raw(git("diff-tree", "-r", "-m", "-z", "--raw", "--no-abbrev", "--root",
                                         "--no-renames", "--no-commit-id", "--diff-filter=ACM", c))
            all_paths = [p for p, _ in ls_tree(local_sha)]
            failures += run(entries, all_paths, show(f"{local_sha}:assets/MANIFEST.toml"), fp)
        return report(failures, mode, fp)
    if mode == "tree":
        rev = argv[2] if len(argv) > 2 else "HEAD"
        fp = Fingerprints() if (GUARD_DIR / "sectors.bin").exists() or _sources() else None
        entries = ls_tree(rev)
        return report(run(entries, [p for p, _ in entries], show(f"{rev}:assets/MANIFEST.toml"), fp),
                      mode, fp)
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
