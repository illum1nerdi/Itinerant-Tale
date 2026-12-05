# Progress log

Newest entry first. One entry per work session or loop iteration. State what changed, what the evidence is (smoke run dir, screenshot, census numbers), and what comes next. Keep entries short. Details belong in commits and `docs/notes/`.

---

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
