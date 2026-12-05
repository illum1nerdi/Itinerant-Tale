# Progress log

Newest entry first. One entry per work session or loop iteration. State what changed, what the evidence is (smoke run dir, screenshot, census numbers), and what comes next. Keep entries short. Details belong in commits and `docs/notes/`.

---

## 2026-12-05: Project bootstrap
- Vendored ps1-recomp as a subtree and ported it to Windows/MinGW. The port covers backtrace shims, a GL 3.3 loader, SDL main handling, a 64 MB stack and unbuffered stdout.
- Analysis: the boot EXE `SLUS_010.40` has 1025 functions and 136 PsyQ matches. Overlay bases were verified (see `tools/vsmap.py`). Upstream's scanner guessed BATTLE's base wrong.
- First light: `ItinerantTale.exe` runs the recompiled boot code (InitHeap, CdInit, first GPU display list). It then stalls with `VSync: timeout` and CD timeouts. Evidence: `I_STAT=0x0005 I_MASK=0x000D` is constant, so IRQs are pending but never delivered.
- Added the tooling: `extract_disc.py`, `find_overlay_base.py`, `disasm.py`, `regen.py`, `smoke.py`, plus the agents `smoke-runner`, `mips-analyst` and `reviewer`.
- **Next:** Phase 1, IRQ delivery.
