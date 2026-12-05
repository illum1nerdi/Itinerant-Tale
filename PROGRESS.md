# Progress log

Newest entry first. One entry per work session or loop iteration. State what changed, what the evidence is (smoke run dir, screenshot, census numbers), and what comes next. Keep entries short. Details belong in commits and `docs/notes/`.

---

## Questions for the user
- **DLSS Frame Generation and the GPL (asked 2026-12-05).** NVIDIA's Streamline/DLSS SDK is proprietary. This project is GPL-3.0 (from ps1-recomp), and shipping a GPL program linked to a proprietary SDK is a licence problem; the GPL's system-library exception probably doesn't cover it. Options: (a) FSR 3 only (MIT, works on every vendor's GPU); (b) DLSS loaded as an optional plugin the user installs separately; (c) get ps1-recomp's authors to agree to a licence exception. Nothing is blocked yet: frame generation needs the hardware renderer first. Recommendation: (a) now, revisit (b) later.

## 2026-12-05: Loop 2, native interrupt delivery
- **Root cause:** HookEntryInt (B(19h)) was routed by the PsyQ HLE to C(01h), so the game's handler buffer was never recorded. Nothing delivered I_STAT & I_MASK to the game. `v_wait`'s spin-count timeout ran out long before a 60 Hz VBlank.
- **Fix** (opt-in with `[runtime] native_irq = true`; other games unchanged):
  - Yield points enter libetc's `trapIntr` through the HookEntryInt buffer (full context save; the setjmp-guard PC is decoded to its `jal` target), and leave on ReturnFromException.
  - New recompiler `[[idle_loops]]` (`configs/idle_loops.txt`): `v_wait`'s back edge yields through `Bios::idleWait`, which sleeps to the next VBlank only on the taken path.
  - `tools/regen.py` applies `configs/hle_disable.txt` (VSyncCallback, plus three wrong-twin PsyQ matches) and now always rebuilds the tools.
  - `PS1_WATCH=0xADDR,...` prints guest words with the 5 s status line.
- **Reviewer pass:** 2 blockers fixed (the idle yield ran on the loop's exit path, costing an extra VBlank per wait; the legacy CD path acknowledged CD interrupts that now belong to the game's handler), plus 4 should-fix items and nits.
- **Evidence:** `runs/20261205-*-irq` (30 s): census clean (no vsync-timeout, no cd-timeout). `Vcount` (0x80032114) goes 0x4AF → 0x5DB over 300 host frames, i.e. 60/s. 1,503 native IRQs in 1,500 frames. VRAM still fully black.
- **Next:** CD-ROM IRQ2 and reads via libds.

## 2026-12-05: Loop 1, rood-reverse names (Phase 0 done)
- New `tools/import_symbols.py` writes `tools/symbols/<MODULE>.txt`: 2,916 names (604 from rood-reverse's `symbol_addrs.txt`, 965 `func_XXXXXXXX` from its INCLUDE_ASM entries, 1,347 C function names) plus 1,366 unnamed function starts, over 108 modules. Only names and addresses are taken (CC0); recorded in THIRD_PARTY.md.
- C names have no address in rood-reverse, so each source file is aligned against the function starts in our own disc's bytes: jal targets, plus addresses after `jr ra` that no same-file branch crosses. A gap between known addresses is named only when the counts match exactly. Placement rate: BATTLE 704/714, BOOT 564/835, most MENU modules complete.
- **Evidence:**
  - All 624 placed BOOT addresses coincide with function starts our analyzer found independently.
  - 90 names agree with our PsyQ signature matches. The 4 that differ are identical-code twins (`CdPosToInt`/`DsPosToInt`, `CdDataCallback`/`_SpuDataCallback`, `CdMix`/`DsMix`), where our matcher picked the wrong twin.
  - `disasm.py 0x8001F6C4` prints `VSync:`; `disasm.py DS_init` shows `<DS_reset_members>`, `<DsReadMode>`, `<VSyncCallbacks>` on its calls; `--xrefs VSync` names the calling function.
- No smoke run: tools-only change, nothing in the runtime or build moved.
- **Next:** Phase 1, IRQ delivery.

## 2026-12-05: Reference research
- Surveyed rood-reverse, VagrantStory-Port, vagrantstory_recomp, RecompOne, psxrecomp, recomp-ui, and the Macross, Disruptor and Simpsons ports. Five research agents ran in parallel. Results and a license table are in `docs/references.md`.
- **Decision (user):** we keep our own codebase. Existing Vagrant Story ports are references only.
- **Decision:** stay on ps1-recomp. Borrow RecompOne's interrupt and overlay designs (MIT, attributed).
- **Boot stall root cause found:** the BIOS table-C SysEnqIntRP/DeqIntRP are off by one and stubbed, and `I_STAT & I_MASK` is never delivered to the game's own libetc (HookEntryInt → `trapIntr`). CD depends on VBlank as well (libcd and libds time out after VSync counts).
- Effect plugins confirmed at 0x800F9800 and added to `tools/vsmap.py` (141 modules).
- ROADMAP Phase 1 rewritten with concrete addresses. **User priorities added:**
  - Controller support with device-matched icons comes first once in-game.
  - Prompt switching must be sticky: an accidental mouse bump must not flip the prompts.
- **Next:** Phase 1, IRQ delivery.

## 2026-12-05: Project bootstrap
- Vendored ps1-recomp as a subtree and ported it to Windows/MinGW. The port covers backtrace shims, a GL 3.3 loader, SDL main handling, a 64 MB stack and unbuffered stdout.
- Analysis: the boot EXE `SLUS_010.40` has 1025 functions and 136 PsyQ matches. Overlay bases were verified (see `tools/vsmap.py`). Upstream's scanner guessed BATTLE's base wrong.
- First light: `ItinerantTale.exe` runs the recompiled boot code (InitHeap, CdInit, first GPU display list). It then stalls with `VSync: timeout` and CD timeouts. Evidence: `I_STAT=0x0005 I_MASK=0x000D` is constant, so IRQs are pending but never delivered.
- Added the tooling: `extract_disc.py`, `find_overlay_base.py`, `disasm.py`, `regen.py`, `smoke.py`, plus the agents `smoke-runner`, `mips-analyst` and `reviewer`.
- **Next:** Phase 1, IRQ delivery.
