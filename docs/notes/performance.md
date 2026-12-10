# Performance profile and baseline

`PS1_PROFILE=1` logs one line every `PS1_PROFILE_SECS` (default 5) seconds to stderr (the RAM log ring), from the game thread's VBlank:

```
[profile] v=602 res=4x n=301 wall 16.66/25.18/29.15 (x1.0 real time) | guest 0.35/0.77/1.25 2% | gpu 10.32/24.68/28.72 62% | shadow ... | idle ... | spu ... | present ...  (ms avg/p95/max, % of 16.67 ms)
```

Each stage is ms **per guest VBlank** as avg/p95/max over the window, then the share of the 16.67 ms frame budget (of the average). `x1.0 real time` is 16.67 / average wall time per VBlank, so it shows the speed the run reached.

| Stage | Thread | What is timed |
|---|---|---|
| `wall` | game | time between two VBlanks |
| `guest` | game | `wall` minus gpu, mdec, snapshot and idle: the interpreter plus the small rest (timers, CD, DMA, pad) |
| `gpu` | game | `executeGP0Command` (rasterising into 1x VRAM, and the N× shadow pass inside it). CPU-to-VRAM pixel writes are not included (they are cheap) |
| `shadow` | game | part of `gpu`: the N× shadow pass (the GPU's own counter; turning the profile on also turns that counter on) |
| `mdec` | game | command and slice decode |
| `cd` | game | `VirtualFs::readSector`: one disc-image sector read (raw file read, CHD hunk decode, ECM rebuild); part of `guest`, which now excludes it |
| `snapshot` | game | the display-buffer snapshot at VBlank |
| `idle` | game | sleeping for the next VBlank (real-time pacing only; 0 at max speed) |
| `spu` | audio callback | `generateSamples` (the game thread in lockstep) |
| `present` | main | `renderFrame`: compose, upload, draw, swap |

`spu` and `present` run on other threads, so they are not part of `wall`. Off, a `Scope` is one load of an inline `bool`; no clock is read (`ps1recomp/ps1Runtime/include/runtime/profile.h`).

Reading p95/max: Vagrant Story renders a new picture every other VBlank, so per-VBlank GPU times are two-humped (about 0 and about 2x the average); p95 is the cost of a drawing VBlank.

## Baseline (2026-12-09, this PC)

Setup: the four `perf-*` checkpoints in `configs/regress.toml` (`python -I tools/regress.py -j 1 --env PS1_INTERNAL_RES=<1|4> perf-field perf-field-max perf-fight perf-fight-max`), Release build, Vulkan window, interpreter, saved states for the fixtures (Wine Cellar field with the menu closed; the first fight, COMMAND menu open, enemies idle). One game copy at a time (one unrelated ItinerantTale.exe from another session was idling on the machine the whole time). Values are avg ms per VBlank from the last 5 s window; "real time" rows are at speed 1, "max" rows at `--speed max`.

| Scene | Res | Speed | wall avg | guest | gpu | of which shadow | snapshot | present (main) | idle | Run |
|---|---|---|---|---|---|---|---|---|---|---|
| Wine Cellar | 1x | 1 | 16.66 | 0.34 | 0.96 | 0 | 0.06 | 0.29 | 15.3 | 20261209-013916-regress-perf-field |
| Wine Cellar | 1x | max | 0.89 (x18.7) | 0.20 | 0.66 | 0 | 0.03 | 0.13 | 0 | 20261209-013941-regress-perf-field-max |
| Fight | 1x | 1 | 16.67 | 0.40 | 0.77 | 0 | 0.06 | 0.29 | 15.4 | 20261209-014017-regress-perf-fight |
| Fight | 1x | max | 0.68 (x24.4) | 0.28 | 0.37 | 0 | 0.03 | 0.12 | 0 | 20261209-014043-regress-perf-fight-max |
| Wine Cellar | 4x | 1 | 16.70 | 0.35 | 10.3 | 9.5 | 0.27 | 2.0 | 5.7 | 20261209-014108-regress-perf-field |
| Wine Cellar | 4x | max | 7.86 (x2.1) | 0.23 | 7.35 | 6.74 | 0.28 | 1.2 | 0 | 20261209-014144-regress-perf-field-max |
| Fight | 4x | 1 | 16.67 | 0.45 | 8.84 | 8.00 | 0.23 | 2.2 | 7.2 | 20261209-014209-regress-perf-fight |
| Fight | 4x | max | 4.41 (x3.8) | 0.28 | 3.87 | 3.51 | 0.26 | 0.92 | 0 | 20261209-014235-regress-perf-fight-max |

(Run dirs are under `runs/`, ignored; each `run.log` holds every window.) The fight is an idle first-fight view, lighter than a fight with spell effects or many models: treat it as a floor, not the worst case.

Findings:

- **At 1x the whole emulation is small:** about 1.3 ms of game-thread time per VBlank in the field (guest 0.34 + gpu 0.96), 1.1 ms in the fight. The headroom at max speed is x19 (field) and x24 (fight). The guest CPU (interpreter) is only 0.2-0.4 ms per VBlank (2% of the frame).
- **At 4x the N× shadow pass is the cost:** 9.5 of 10.3 ms of `gpu` in the field (57% of the frame budget on the game thread), 8.0 of 8.8 ms in the fight. Everything else on the game thread is under 1.5 ms. Max-speed headroom falls to x2.1 (field) and x3.8 (fight): a 60 fps display would be fine at 4x on this PC, but a slower CPU would not. On a drawing VBlank the game thread spends ~20-25 ms (p95 `gpu` 24.7 ms), which only fits because the game draws every other VBlank; a CPU several times slower than this one would miss it (not measured).
- **Presenter (main thread):** 0.3 ms at 1x, 2 ms at 4x; not a bottleneck but it grows with N².

Top two hotspots:

1. **The N× shadow pass** (inside `gpu`, game thread): 6.7-9.5 ms per VBlank at 4x, about 90% of all game-thread time there.
2. **The 1x rasteriser** (rest of `gpu`): 0.4-1.0 ms per VBlank; after that the interpreter at 0.2-0.4 ms. At 1x there is no real hotspot.

## What a multi-core split would target first

1. Move the shadow pass off the game thread. It only writes the display-only N× buffer, which is read at VBlank (the snapshot), never by the guest, so it needs no synchronisation on VRAM reads: queue the draw (the already-built `HiResTri`s) and render in a worker, joining at VBlank. The worker prototype in `hardware-renderer.md` matched the inline hashes; this would take 4x from ~10 ms to ~0.5 ms of game-thread time. Band-split large triangles across workers if one worker is not enough (8 ms of shadow work over 4 workers is 2 ms).
2. After that, the 1x rasteriser (about 1 ms): threading it needs the DuckStation-style command queue with syncs on VRAM reads and GPUSTAT; worth it only if handheld measurements (Steam Deck / ROG Ally, still to do) show the 1x game thread near budget. They are not measured yet; this PC has x19-x24 headroom at 1x.
3. SPU, MDEC and CD are each below 0.2 ms per VBlank here (MDEC is 0 outside movies; not measured during a movie), so threading them gains nothing yet; re-measured in a movie: see "MDEC on a worker" below.

## Open

- Handheld-class CPU numbers (the profile line is the tool; run `perf-*` there).
- A fight with spell effects is not in the baseline. (The movie `mdec` is measured below.)

## Shadow worker (increment 2, 2026-12-09)

At scale 2x-4x the N x shadow pass of polygons runs on one worker thread (`PS1_SHADOW_THREAD=0` keeps the inline path; default on). Stage columns changed: `shadow` is now the **worker's** time (no longer part of `gpu`), and a new `swait` column is game-thread time blocked on the worker (a full queue, a snapshot or a join; it is counted inside `gpu` or `snapshot`).

How it works (`GPU::ShadowQ` in `gpu.cpp`):

- The game thread queues each polygon's shadow pass as a job: the `HiResTri` plus a copy of every draw-state field the pass reads (mask bits, dither, blend mode, texture window, texture-filter and hi-res-dither settings, clip). Settings are captured at submission, so a setting change needs no join.
- Textures: the worker owns `wv_`, its own copy of 1x VRAM. Every 1x VRAM write (`plot()`, `forgetHiRes()`) is logged as (index, old word, new word, how to re-tag) and shipped, in order, between the polygons, so a texture or CLUT fetch sees VRAM exactly as it was when the polygon was submitted. (Chosen over snapshotting texture pages per job: it needs no knowledge of which texels a polygon reads, and VRAM writes are already one funnel.) The tags and the shadow samples are the worker's alone.
- The snapshot (`buildHiResFrame`) waits only for jobs whose rectangle can touch the display area (jobs after the last such one cannot), then copies the display area's tags, samples and words from the worker's VRAM. Draws into the other buffer of a double-buffered game therefore overlap the snapshot. A join (`shadowJoin`) waits for everything: internal-res switch (`applyInternalRes` joins before its snapshot handshake, `setInternalRes` again before swapping buffers), load state / `loadVram` / `reset` / true-colour switch (`resetHiResTags`, which then re-copies VRAM), shutdown.
- Inline fallbacks (join first, then the old code on the game thread): texture replacement, model/room replacement packs, the PS1_PGXP_PROBE fill. They read or write the shadow buffers directly.

Checks: `ps1Runtime_tests` `GpuShadowThread.*` renders one random GP0 stream (flat, Gouraud, textured 4/8/15-bit, semi-transparency, mask bits, dither, sprites, fills, copies, uploads, double buffering, draws into the shown buffer, Clean geometry, texture filtering, live scale switches, whole-VRAM loads) inline and threaded and compares the 1x VRAM, the live N x picture and the snapshot frame every frame (a mutant that skips the snapshot wait fails it). `tools/gpu_replay --shadow-thread 0|1 --internal-res 2|4 --hires-hash --snapshot-hash` on two game recordings (Wine Cellar, 21911 VBlanks; first fight, 31122): every `hires` and `snap` hash and the final VRAM hash are identical, inline vs worker, at 2x (cellar) and 4x (both).

### Before / after at 4x (this PC, one game copy at a time, nothing else running)

avg ms per VBlank, last 5 s window (`runs/20261209-0246*` worker, `-0247*..-0249*` inline):

| Scene | Speed | Path | wall | gpu (game) | shadow | swait | snapshot (game) | idle |
|---|---|---|---|---|---|---|---|---|
| Wine Cellar | 1 | inline | 16.68 | 10.35 | 9.46 (game) | 0 | 0.21 | 5.80 |
| Wine Cellar | 1 | worker | 16.69 | 1.37 | 10.77 (worker) | 2.09 | 2.27 | 12.66 |
| Wine Cellar | max | inline | 7.85 (x2.1) | 7.41 | 6.78 | 0 | 0.22 | 0 |
| Wine Cellar | max | worker | 7.40 (x2.3) | 0.83 | 6.79 (worker) | 6.13 | 6.34 | 0 |
| Fight | 1 | inline | 16.67 | 8.74 | 7.89 | 0 | 0.22 | 7.27 |
| Fight | 1 | worker | 16.67 | 1.20 | 8.05 (worker) | 0.98 | 1.14 | 13.87 |
| Fight | max | inline | 4.44 (x3.8) | 3.94 | 3.56 | 0 | 0.24 | 0 |
| Fight | max | worker | 4.02 (x4.1) | 0.50 | 3.56 (worker) | 3.05 | 3.25 | 0 |

Reading it: the game thread's draw cost falls from 8-10 ms to about 1 ms and the freed time is idle (13 ms of 16.7). The throughput ceiling at max speed barely moves (x2.1 to x2.3, x3.8 to x4.1) because the game flips to the buffer it has just drawn, so the VBlank snapshot waits for that picture's shadow work (`swait` 3-6 ms avg, 20-40 ms on a drawing VBlank): one worker is now the bottleneck, and the shadow pass is as long as before. The p95 of the game-thread frame no longer includes the shadow pass, but the snapshot wait on a drawing VBlank does. Next: band-split big triangles over more workers (the queue and the display-rect wait already allow it: only the job split and a per-band join are new).

## Banded shadow workers (increment 3, 2026-12-09)

The shadow pass now runs on K worker threads (`PS1_SHADOW_THREADS=K`; default `min(hardware threads - 2, 4)`, at least 1; `1` = the single worker of increment 2; `0` or `PS1_SHADOW_THREAD=0` = inline). Design (`GPU::ShadowQ` in `gpu.cpp`):

- Every worker sees every job, in submission order, but draws only the 1x pixel rows `y % K == its id` (`RasterEnv::bandK/bandId`; `rasterShadow` skips the other rows at the top of its row loop). A tag, its N x N block of samples and the block's materialising all lie in one 1x row, so the workers write disjoint parts of `hrVram_` and `hrTag_`; per-pixel blend order is unchanged.
- No worker waits on another: each has its own copy of 1x VRAM (`wvs_[id]`, 1 MB) and replays the whole plot log into it (word writes for all rows, tag writes only for its rows). A texture or CLUT fetch therefore sees VRAM as at submission, as before. The snapshot reads `wvs_[0]` after every worker is past the jobs that can touch the display (`ShadowQ::done` = jobs all workers finished; a job stays queued until the last worker is through it, then the front is popped).
- Rows interleave (not contiguous bands) because the game draws into a 240-row part of VRAM; `% K` balances any such area.
- Unchanged: the queue (16 MB cap), joins, the inline fallbacks (replacement packs, probe fill) and everything on the game thread. Cost: the log replay and per-triangle setup are repeated K times (`shadow` in the profile is now **summed over workers**, so it reads 10-25% higher than with one worker for the same work).

Checks: `GpuShadowThread.*` compares inline against K = 1, 2 and 4 (VRAM, live picture and snapshot, every frame; plus the trailing-sprite snapshot from another thread). `tools/gpu_replay --shadow-thread K --hires-hash --snapshot-hash` (now K workers, 0 inline) on the Wine Cellar (21911 VBlanks) and first-fight (31122) recordings: the hash files (every `hires`, `snap` and the final VRAM hash) are byte-identical for K = 0, 1, 2, 4 at 4x (both) and 2x (cellar). Full unit-test binary 1798 passed; regress (interp, `-j 4`) 67/67.

### K = 1 vs K = 4 at 4x (this PC, 32 hardware threads, one game copy at a time, CPU load about 10% before the runs, nothing else of ours running)

avg ms per VBlank, last 5 s window (`runs/20261209-0421*`..`0424*`): 

| Scene | Speed | K | wall | gpu (game) | shadow (sum of workers) | swait | snapshot | idle |
|---|---|---|---|---|---|---|---|---|
| Wine Cellar | 1 | 1 | 16.64 | 1.35 | 11.05 | 2.10 | 2.33 | 12.58 |
| Wine Cellar | 1 | 4 | 16.70 | 1.87 | 13.60 | 0.27 | 0.53 | 13.87 |
| Wine Cellar | max | 1 | 7.55 (x2.2) | 0.81 | 6.92 | 6.27 | 6.51 | 0 |
| Wine Cellar | max | 4 | 2.39 (x7.0) | 0.90 | 7.39 | 1.06 | 1.28 | 0 |
| Fight | 1 | 1 | 16.67 | 1.17 | 8.09 | 0.69 | 0.93 | 14.08 |
| Fight | 1 | 4 | 16.71 | 1.88 | 10.84 | 0.17 | 0.44 | 13.85 |
| Fight | max | 1 | 4.05 (x4.1) | 0.49 | 3.57 | 3.06 | 3.29 | 0 |
| Fight | max | 4 | 1.46 (x11.4) | 0.57 | 3.78 | 0.40 | 0.61 | 0 |

Reading it: max-speed throughput at 4x goes from x2.2 to x7.0 (field) and x4.1 to x11.4 (fight), about 3x. At 1x speed the snapshot wait (`swait`) falls from 2.1 to 0.3 ms (field), so the drawing VBlank no longer spikes. The `gpu` column rises 0.5-0.7 ms with K = 4 because more jobs and threads are contended on the queue mutex and condition variable (the game thread's `submit` notifies four workers). Not measured: handheld CPUs (fewer cores: K = hardware threads - 2 gives 2 on a 4-thread machine).

### Notify cost follow-up (increment 3b, 2026-12-09)

Note on the profile columns: `shadow` (`hrNanos_`) is **CPU time summed over all K workers**, not wall time, so with K = 4 it can exceed the frame time (field: 13.6 ms of work spread over 4 threads).

Hypothesis: the game thread's `gpu` rises 0.5-0.7 ms at K = 4 because `ShadowQ::submit` calls `notify_all` per job. Change: the queue counts threads blocked on each condition variable (`idleWorkers`, `waitDone`, `waitSpace`, changed under the mutex) and the game thread / workers call `notify_all` only when that count is non-zero; a waiter counts itself in under the lock before it sleeps (predicate re-checked under the same lock), so no wakeup is lost. Output unchanged. **Not merged** (main session, 2026-12-09): a ~0.1 ms gain did not justify extra wakeup bookkeeping in reviewed threading code; the measurement is kept here (branch `worktree-agent-aeae57d7a46c60907`, be4dabe).

4x, one game copy at a time, `regress.py --env PS1_INTERNAL_RES=4`, avg ms per VBlank, last 5 s window:

| Scene | K | gpu before | gpu after | wall before / after |
|---|---|---|---|---|
| Wine Cellar, 1x speed | 4 | 1.85 | 1.74 | 16.67 / 16.70 |
| Fight, max speed | 4 | 0.58 | 0.57 | x11.2 / x11.3 |
| Wine Cellar, 1x speed | 2 (after) | | 1.40 | |
| Wine Cellar, 1x speed | 1 (after) | | 1.33 | |

Result: only about 0.1 ms (inside run-to-run noise). The notify was not the main cost. `gpu` grows with K (1.33, 1.40, 1.74) which looks like memory-bandwidth / cache contention from more threads writing `hrVram_`/`hrTag_` and replaying the plot log, not lock traffic. Batching several jobs per publish was considered and not done: `shadowFlush` is called after every GP0 command so that a snapshot from another thread sees that command's 1x writes, and publishing later would break that guarantee.

## Where load time goes per sector (2026-12-09, load turbo follow-up)

Question (ROADMAP "Fast loading", "still open"): with fast loading the game takes at most ~380 sectors/s, so is the limit the host (guest copy loops, CD/DMA emulation, MDEC)? Method: `PS1_PROFILE=1`, `PS1_MOVIE_STATS=1`, the `[load-turbo]` log lines, runs at 1x and at `--speed max` with `PS1_LOAD_TURBO=0`.

Findings (interpreter, this PC, other agents' games running, so treat ms as +-10%):

- **Not the host.** At `--speed max` (no pacing, no turbo) the whole New Game transition (~157 guest VBlanks, ~800 sectors, 21 files) ran in 51 ms wall; a 373-sector VBlank window took ~15 ms wall, so all host work per sector (guest copy loops, the CD controller, the DMA, the bank and delivery hooks) is at most ~40 us, i.e. 25,000 sectors/s of headroom against the ~380 sectors/s the game consumes at 1x (`runs/20261209-111222-base-ng-max`). The guest CPU during these loads is 0.1-0.4 ms per VBlank at 1x. The `capped` figure in `PS1_MOVIE_STATS` is the game's own per-frame ReadN pacing (one chunk of ~20 sectors per guest VBlank), not host time.
- **At 1x the load is counted in guest VBlanks**, not sectors: the loader issues one read per frame and, after the last file, BATTLE's transition waits out ~48 frame-counted VBlanks (`vs_battle_screenTransitionStep` 3, then 7; no I/O, black screen) that no sector rate can shorten (`runs/20261209-111547-before-ng`, `PS1_LOAD_TRACE=1`).
- **The load turbo (8x) was only on while `cdQueueCount`/`disk.state` were busy**, so the ~48 frame-counted VBlanks of step 3 after the last file ran at 1x: ~0.5 s of a 0.94 s New Game transition.

Change (after review): the turbo also covers step 3 (`vs_battle_screenTransitionStep` == 3, zone entry) after the last read, for at most 60 VBlanks since the last busy one (`kNoIoCap`). Steps 1, 2 and 4 are the visible fades/wipes and stay at 1x (making them faster is a user decision). The event state byte 0x800F4C34 cannot gate it: it is 4 (running) throughout New Game's step 3, so requiring idle would remove the whole gain. `PS1_LOAD_TURBO_IO_ONLY=1` gives the old behaviour for A/B; `PS1_LOAD_TRACE=1` logs each no-I/O extension (`[load-trace] step3 no-IO extension: N VBlanks ... ev= ticks=`). Deterministic runs are unaffected: the guest sees the same VBlank/IRQ order, only host wall time changes.

Extension lengths seen: New Game 5, 6, 2, 2, 2, 6 and one of 48 VBlanks (vsync 1339-1387; the cap of 60 was not reached; run s3-ng); past-the-dragon fixture 4 and 5 VBlanks; past-the-wyvern none. No boss room was traced. Audibility was not isolated per span (`PS1_SPU_STATS` is per second); the sound-tick rate over the New Game turbo stayed at 236-243/s.

| Measure (1x, `[load-turbo] transition`) | before (IO only) | after | Runs |
|---|---|---|---|
| New Game (title START to field) | 936 ms | 455 ms | before-ng 20261209-112756, s3-ng |
| Zone warp (debug warp 9:0 to 40:0) | 1003 ms | 1017 ms | before-warp 20261209-112926, after-warp 20261209-120335 |
| Continue from a save | 160 ms | 175 ms | unchanged |
| Sectors/s the guest consumes | ~380 (capped, 1x, no turbo) | unchanged | the bound is per-frame reads |
| Intro movie decode | 0.23 ms mdec + 0.9 ms guest per VBlank | unchanged | base-movie |

The first version of this change (all of steps 1-4) cut the zone warp to 301 ms, but that gain was the visible fades running at 8x, not black-screen waiting; the warp has no step-3 slack, so it does not change now.

Possible next steps (not done): faster fades (user decision), a higher `[load_turbo] speed` (the host needs only ~0.33 ms per VBlank at max; it touches the music-tempo compensation), or a loader patch that queues more per frame.

## SPU on a worker: measured, not worth doing (2026-12-09)

Question (ROADMAP Phase 3 "Performance and multi-core"): is moving SPU mixing to a worker, fed by cycle-stamped register writes, worth it?

Finding: **the mixer is already off the game thread.** `SPU::generateSamples` runs on the SDL audio callback thread; the game thread only appends register writes to a queue (`pending_`, stamped with the wall time of the write; replayed in order inside the mix) under a mutex. The `spu` profile column is therefore audio-thread time, never part of `wall`. Only in lockstep (`PS1_STEP`) does the game thread mix, and that is a test mode. What stays on the game thread is the queue append and the few exact register reads (ENDX, SPUSTAT), which are cheap.

Measure: `python -I tools/regress.py -j 1 --env PS1_PROFILE=1 --env PS1_SPU_STATS=1 perf-field perf-field-max perf-fight perf-fight-max` (1x internal res; last 5 s window; ms per VBlank avg/p95/max on the audio thread):

| Scene | Speed | spu avg/p95/max | % of 16.67 ms | game-thread wall | Run |
|---|---|---|---|---|---|
| Wine Cellar | 1x | 0.18 / 0.39 / 0.66 | 1% | 16.67 (x1.0) | 20261209-131640-regress-perf-field |
| Wine Cellar | max | 0.01 / 0.00 / 0.47 | 0% | 0.97 (x17.2) | 20261209-131705-regress-perf-field-max |
| Fight | 1x | 0.23 / 0.48 / 0.83 | 1% | 16.72 (x1.0) | 20261209-131730-regress-perf-fight |
| Fight | max | 0.02 / 0.00 / 0.47 | 0% | 0.75 (x22.2) | 20261209-131756-regress-perf-fight-max |

At max speed the mixer still produces audio at real time (it is paced by the device), so per guest VBlank it is ~0.02 ms. Game-thread cost of SPU work is below the profile's resolution. A movie was not measured (no regress checkpoint plays one; tests skip the opening); XA decode runs in the CD path, not the mixer.

Recommendation: do not build `PS1_SPU_THREAD`. It would add a second queue, cycle stamps and sync points for ENDX/IRQ reads, with a determinism risk in lockstep and save states, for no game-thread gain. Revisit only if a handheld shows the audio callback missing deadlines (underruns), which is a callback-budget problem (mixing 24 voices at 44.1 kHz), not a game-thread one.

## MDEC on a worker: measured, not worth doing (2026-12-09)

Question (ROADMAP Phase 3 "Performance and multi-core", step 3): is decoding MDEC macroblocks on a worker, with the DMA completing when the frame is ready, worth it?

Method: the opening (`smoke.py --full-intro`, so the logos, the title screen and `MOV/TITLE.STR`; the only movie reachable without a fixture, and a dedicated short run rather than a test), `PS1_PROFILE=1 PS1_MOVIE_STATS=1`, Release build, 1x internal res, one game copy on the machine. The movie is guest VBlanks ~850-3300 (about 40 s at 1x; it decodes ~15 frames/s, 2-7 decodes per 60 VBlanks). ms per guest VBlank, avg/p95/max over a 5 s window (1x) or the whole movie (max):

| Run | Speed | mdec avg/p95/max | % of 16.67 ms | guest (interp + CD + DMA) | wall | Run dir |
|---|---|---|---|---|---|---|
| Movie, steady windows | 1x | 0.28-0.32 / 1.5-1.7 / 2.0-2.9 | 2% | 2.2-2.5 (14-15%) | 16.67 (paced) | runs/20261209-182641-mdec-1x |
| Movie, first window incl. logos+title+movie (3846 VBlanks) | max | 0.02 / 0.00 / 0.55 | 0% | 0.16 | 0.26 (x64) | runs/20261209-182835-mdec-max2 |
| Outside movies (title, load, field) | 1x and max | 0.00 | 0% | | | same runs |

Findings:

- **MDEC is about 2% of the frame budget at 1x during the movie and exactly 0 outside it.** The worst single VBlank is 2.9 ms (one decode on a drawing VBlank), well inside the 16.67 ms budget, and at max speed the whole movie costs 0.02 ms per VBlank on average. The movie as a whole runs at x64 real time on the game thread; it is never the limit.
- The larger movie cost is `guest` (2.2-2.5 ms per VBlank, 14%): the CD/XA sector delivery, the guest's own copy loops and the DMA, not the decode. It is not MDEC work, so an MDEC worker would not touch it.
- A worker would add risk (a status/IRQ ordering change, save states mid-movie, shutdown) for at most ~0.3 ms per VBlank of game-thread time, and it would only change timing on a handheld if the 1x game thread were near budget there (still to measure).

Decision: step 3 is not needed; MDEC stays inline. Revisit only if the handheld `PS1_PROFILE` shows `mdec` above ~10% of the budget during movies.

## CD reads and image decoding on a worker: BIN not needed, CHD worth a small read-ahead (2026-12-09)

Question (ROADMAP "Performance and multi-core", step 4): is the game-thread cost of disc reads and image decoding large enough to prefetch on a worker?

Method: a new profile stage `cd` times `VirtualFs::readSector`, the single choke point for the CD controller's sector reads (cold OS cache included). Release build, 1x internal res, one game copy, `PS1_PROFILE=1 PS1_PROFILE_SECS=1`, whole 40-60 s runs; per-1 s-window values aggregated as: avg over the run, then the busiest 1 s window (that is the load), and the largest single-VBlank `cd` seen. Images: the USA BIN/CUE (the regress disc) and the Europe BIN/CUE and CHD (`PS1_DISC`; the only CHD on the machine; zlib/LZMA/FLAC hunks by chdman). **ECM was not measured**: no ECM image exists here and there is no encoder; see the ECM note below. Scenes: `warp-snowfly` and `warp-quarry-53-3` fixtures (warp = a zone load; USA disc only, the Europe disc has other RAM addresses so the warp waits time out there), New Game from the title (`boot-to-new-game` input, 40 s, includes the opening load), and the title movie (`smoke.py --full-intro`, Europe disc, 70 s at 1x / 25 s at max). ms per VBlank:

| Image | Scene | Speed | cd avg (whole run) | busiest 1 s window avg / p95 / max | % of 16.67 ms in that window | worst single VBlank |
|---|---|---|---|---|---|---|
| BIN (USA) | warp Snowfly | 1x | 0.014 | 0.06 / 0.09 / 0.15 | 0.4% | 2.6 ms (first, cold read) |
| BIN (USA) | warp Quarry 53:3 | 1x | 0.014 | 0.06 / 0.10 / 0.21 | 0.4% | 1.6 ms |
| BIN (USA) | New Game | 1x | 0.017 | 0.06 / 0.10 / 0.13 | 0.4% | 0.27 ms |
| BIN (USA) | warp Snowfly / Quarry / New Game | max | 0.000 | 0.00 / 0.01 / 0.09 | 0% | 1.4 / 1.7 / 0.13 ms |
| BIN (Europe) | New Game | 1x | 0.081 | 0.29 / 0.54 / 7.2 | 1.7% | 8.0 ms (cold file) |
| BIN (Europe) | movie | 1x | 0.126 | 0.30 / 1.50 / 6.3 | 1.8% | 6.9 ms |
| BIN (Europe) | movie | max | 0.003 | 0.02 / 0.02 / 4.2 | 4% | 4.2 ms |
| CHD (Europe) | New Game | 1x | 0.89 | 3.53 / 6.5 / 9.5 | 21% | 9.5 ms |
| CHD (Europe) | movie | 1x | 0.74 | 3.92 / 8.4 / 18.9 | 24% | 18.9 ms |
| CHD (Europe) | New Game | max | 0.005 | 0.71 / 2.2 / 3.3 | 76% of that second's wall (0.94 ms) | 3.5 ms |
| CHD (Europe) | movie | max | 0.089 | 0.66 / 2.0 / 3.2 | 78% of that second's wall | 3.3 ms |

(The CHD warp rows are not valid: the Europe disc fails the USA-address waits; the CHD New Game and movie rows are.) The warps on BIN cost the same as New Game; a room change reads much less than either.

Findings:

- **BIN/CUE: not needed.** During loads the whole read path is 0.06 ms per VBlank (0.4%), under 0.5 ms in the busiest window, and at max speed it is 0.00-0.02. The worst single VBlanks (1.6-8 ms) are first touches of the file by the OS (a cold cache on the Europe image, the very first sector of a run), not decode. A prefetch thread would only hide the OS read, which the OS read-ahead already does on a warm file.
- **CHD: the read is a real cost.** `disc_image_chd.cpp` keeps one decoded hunk (`framesPerHunk_` frames) and calls `chd_read` synchronously on the game thread whenever the stream crosses into a new hunk. In load and movie windows this is 21-24% of the frame at 1x (avg 3.5-3.9 ms, p95 6.5-8.4 ms) and the worst single VBlank is 9.5 ms (New Game) to 18.9 ms (movie), which is more than the 16.67 ms budget, so one VBlank is late; in a real-time run that appears as a single longer frame, not a sustained slowdown (the whole-run average is 0.7-0.9 ms, 4-5%). At max speed the busiest second spends 0.7 of its 0.94 ms per VBlank in `cd`: loading from a CHD is roughly 3-4x slower than from a BIN there. That is above the "10% during loads" line in the task, so a worker is justified for CHD, though only as a small read-ahead.
- **ECM (not measured):** `disc_image_ecm.cpp` rebuilds each sector from the stream (EDC/ECC) behind a one-sector cache, under `ioMu_`, with the index built in the background (open + first read 1.5 ms warm, 1.5 s cold per the disc-format work). Expect a cost between BIN and CHD; measure it when an ECM exists (`ecm`-encoded `Vagrant Story (Europe).bin.ecm` from the user) with the same `cd` bucket before building the worker for it.
- The movie's `guest` (2.0-2.2 ms) is unchanged by the image format; it is the guest's own CD/XA work, as measured under "MDEC on a worker".

### Smallest worker design (not built)

Sequential read-ahead inside the image class, below `VirtualFs::readSector`; nothing above changes:

1. `ChdDiscImage` gets a second hunk buffer and one worker thread. `locate()` on entering hunk h posts "decode h+1" (only if h+1 is in a stored track, not the one already cached). The worker calls `chd_read` into the spare buffer (libchdr's `chd_file` is not thread-safe, so the worker is the only caller of `chd_read` after open: the game thread asks it for a hunk and waits when its one-hunk window misses, i.e. on a seek).
2. Determinism: the bytes returned are identical whichever thread decoded them, and guest timing is driven by the CD controller's cycle model, not by host time, so lockstep, regress and save states see no difference. The only host-visible change is when the work happens. Seeks (LBA outside h, h+1) fall back to the synchronous path. `PS1_CD_THREAD=0` keeps the inline path for A/B hash comparison.
3. Shutdown and save states: join the worker in the image destructor; a save state records only the LBA, so the prefetched hunk is dropped on load.
4. Expected result: the sequential streams (loads, movies) leave only the game thread's copy from the ready hunk, about the BIN cost (0.06 ms). Needs a `reviewer` pass (threading) and a `[profile] cd` before/after on `cd-newgame-1` and the movie with the CHD.
5. ECM would reuse the same read-ahead (one thread, next chunk) once measured.

Decision: step 4 is **measured: BIN not needed; CHD needs the read-ahead above (not built; a separate ROADMAP item)**. Runs: `runs/20261209-20*-regress-cd-*`, `runs/*-cd-movie-*`.

### CHD read-ahead built (2026-12-09)

`disc_image_chd.cpp`: a 4-slot LRU of decoded hunks plus one worker thread that decodes the hunk after each newly loaded one (only when the new hunk follows one already held, or the cache is empty; a seek prefetches nothing). `chd_read` is called only under `chdMu_` (worker, or the game thread on a miss, which then waits out any in-flight decode); bytes are identical whichever thread decoded them and guest timing is untouched. `PS1_CD_THREAD=0` = no thread; `PS1_CD_SLOTS=1` = the old one-hunk cache (A/B). Joined in the destructor before `chd_close`; a disc swap is a new object. BIN/CUE and ECM untouched.

**A finding the design missed:** the guest reads two streams about 2 hunks apart and alternates between them (hunk sequence 32220 32221 32222 32220 32222 32220 32222 ...), so the old one-hunk cache re-decoded on almost every read (a New Game window: 1315 decodes vs 300 prefetch hits before the cache was added). The slot cache alone removes most of the cost; the thread removes the rest.

Europe CHD, Release, 1x internal res, one game copy, `PS1_PROFILE=1 PS1_PROFILE_SECS=1`; `cd` ms per VBlank, busiest 1 s window avg / p95 / max, then run avg and worst single VBlank. (A model-replacement worker's game copies were running on the machine; legacy rows are lower than merge 115's, so treat as +-30%.)

| Scene | Speed | Legacy (THREAD=0 SLOTS=1) | 4 slots, no thread | 4 slots + worker (default) |
|---|---|---|---|---|
| New Game | 1x | 1.95 / 3.20 / 4.18; run 0.49; worst 4.9 | 0.21 / 0.62 / 1.67; run 0.060; worst 2.2 | 0.07 / 0.55 / 1.10; run 0.005; worst 1.1 |
| New Game | max | 0.61 / 2.35 / 3.75; run 0.016; worst 3.8 | 0.04 / 0.45 / 0.92; worst 0.9 | 0.01 / 0.00 / 1.07; worst 1.1 |
| Title movie | 1x | 2.01 / 3.39 / 3.70; run 0.43; worst 5.8 | 0.19 / 0.66 / 0.80; run 0.108; worst 1.7 | 0.08 / 0.78 / 1.38; run 0.009; worst 1.4 |
| Title movie | max | 0.77 / 2.41 / 3.76; run 0.078; worst 3.8 | 0.12 / 0.56 / 1.46; worst 1.5 | 0.02 / 0.20 / 1.12; worst 1.3 |

Busiest-window average: 12% of the frame -> 0.4-0.5% at 1x; the worst VBlank (4.9-5.8 ms legacy here; 9.5-18.9 ms in merge 115) is now about 1.1-1.4 ms. The remaining max is the first hunk after a seek (synchronous). Tests: prefetch hit, seek fallback, interleaved streams, shutdown with work in flight, threaded vs inline identical over a whole image in sequential and random order (`DiscImageTest.Chd*`).
