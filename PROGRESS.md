# Progress log

Newest entry first. One entry per work session or loop iteration. State what changed, what the evidence is (smoke run dir, screenshot, census numbers), and what comes next. Keep entries short. Details belong in commits and `docs/notes/`.

---

## 2026-12-31: BIOS calls follow the documentation (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** several BIOS functions answered at another function's number, about 20 simple ones were missing, null pointers weren't refused, and callback events read as ready. UnDeliverEvent stays a stub until a card save and load can be tried with the disc. This was the last unchecked area of the ledger. Details: `docs/notes/accuracy.md`.
- **Evidence:** psx-spx's rules are unit tests; 20 fail on the old code; 766 related unit tests pass on Linux. Reviewed. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud). Worth a look on the PC: boot, a card save and load.

## 2026-12-31: CPU load delays and I/O widths follow the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** byte and halfword accesses to hardware registers, the load delay of LWL/LWR and coprocessor reads, read-only COP0 registers. Exceptions and memory speed still differ. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `cpu/io-access-bitwidth` log and the psx-spx rules are unit tests; 10 were run on the old code and fail there; 1,003 related unit tests pass on Linux. The interpreter benchmark went from about 485 to 470 MIPS on the cloud machine (calls: 435 to 405). Reviewed. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud). Worth a look on the PC: boot, intro movie (it writes a DMA register by byte), a battle.

## 2026-12-31: CD drive answers follow the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** GetlocL and GetlocP positions, a read without a new Setloc, error replies, and the status Pause, Stop and Init report. The seek status bit and command timing still differ and need the disc. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `cdrom/getloc` log and the psx-spx rules are unit tests; 14 fail on the old code; 465 unit tests for the CD, DMA, BIOS and save states pass on Linux. Reviewed: the game's own load sequence (Pause, Setmode, Setloc, ReadN, GetStat) isn't affected. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud). Worth a look on the PC: boot, intro movie, New Game, and a PAL disc.

## 2026-12-31: Sound registers, sweeps and pitch modulation follow the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** most sound registers read 0 instead of what was written, status bits were missing, pitch modulation ignored the envelope, and volume sweeps with the negative phase jumped. The SPU's mute and enable bits stay ignored until the game's value is seen on the PC. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `spu/memory-transfer` register test and the psx-spx rules are unit tests; 13 of them fail on the old code; 251 sound, DMA and save-state unit tests pass on Linux. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud). If it uses pitch modulation or negative sweeps, those sounds change.

## 2026-12-31: Movie decoder keeps its place after full blocks (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** a picture block with all 64 coefficients and no end code made the MDEC skip the start of the next block, losing macroblocks. Colours still round up to 4 of 255 levels differently from a console. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `mdec/frame` now decodes to all 300 macroblocks (296 before); two unit tests fail on the old code; 161 MDEC, DMA and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud). Its movies may always send end codes, and then look the same as before.

## 2026-12-31: GPU status register matches the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** GPUSTAT now shows the draw mode, the DMA request and a waiting VRAM read, and GP1(10h) returns the texture window as it was set. Busy bits, the scanline bit and the GPU interrupt stay unmodelled. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `gpu/gp0-e1` results and the idle readings of `gpu/gpustat` are unit tests that fail on the old code; 797 GPU, DMA, memory, BIOS, PsyQ and save-state unit tests pass on Linux. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: Overlapping VRAM copies match a console picture (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** a VRAM block copied a little to its right, over itself, repeated its first pixels; transfer sizes past 1024 x 512 weren't cut. Blending and the mask bit already matched. Fill rounding still differs, on purpose for now. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `gpu/vram-to-vram-overlap` matches on every pixel (3,335 differed); the copy and size tests fail on the old code; 572 GPU, texture, PsyQ and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: Texture coordinates match a console picture (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** stretched textures on polygons sat up to half a texel off at 1x. Widescreen and internal resolutions above 1x keep their own sampling; their CPU shadow pass now also refreshes blocks under transparent texels, or the new 1x rounding could have brought old pixels back. Flips and the CLUT cache differ from a console and stay so. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `gpu/uv-interpolation` matches on every pixel (15,860 differed; new unit test); 319 GPU and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: Lines match a console picture (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** slanted lines put some pixels one off, flat lines weren't dithered, shaded ones were slightly too dark. Rectangles and clipping already matched. The widescreen buffer draws its own lines, as before. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `gpu/lines` matches on every pixel (986 differed; new unit test, fails on the old code); 318 GPU and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: Gouraud shading matches console pictures (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** shaded polygons in VRAM were up to one 15-bit step too dark. Triangle shapes, quad seams and blending already matched. Widescreen and internal resolutions above 1x use their own passes and look as before. Details: `docs/notes/accuracy.md`.
- **Evidence:** ps1-tests' `gpu/triangle`, `gpu/quad` and the shaded half of `gpu/uv-interpolation` now match on every pixel (three new unit tests; the two shaded ones fail on the old code); 317 GPU and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: Timers match the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** system-clock timers ran 1.6 times too fast; resetting at the target raised a false overflow; toggle interrupts, mode bit 10, timer 2's stop modes and its divide-by-8 remainder. Details and gaps: `docs/notes/accuracy.md`.
- **Evidence:** 10 new console-result unit tests (9 checked to fail on the old code); timer, memory, save-state, interrupt and PsyQ unit tests pass on Linux. The save-state format is unchanged.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-31: DMA registers and SPU reads match the console (branch claude/project-thread-49h5ws)
- **Fixed (hourly accuracy check):** OTC runs in every sync mode and keeps only its three writable CHCR bits; DMA from sound RAM and from VRAM returns data instead of zeros; MADR/BCR end values; linked lists stop at any address past 8 MB. Details and the differences left alone: `docs/notes/accuracy.md`.
- **Evidence:** 10 new unit tests (8 checked to fail on the old code); the DMA, GPU, SPU, CD, MDEC, BIOS, PsyQ and save-state unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud).

## 2026-12-30: GTE matches a real PS1 on all of ps1-tests' cases (branch claude/project-thread-49h5ws)
- **Asked:** check the engine against the original every hour, fix what differs and merge it. Ledger and order of work: `docs/notes/accuracy.md`.
- **Found and fixed:** 820 of 1,150 console-recorded GTE cases gave a wrong result (lighting added the back colour twice, NCDS/NCDT/CDP ignored the primitive's colour, a mistyped divide table, FLAG overflow rules), and register reads weren't extended. Now 0.
- **Evidence:** the 1,150 cases replayed outside the repo; 213 of them are the new unit test `GteConsoleVectors`; the GTE, PGXP, model, widescreen, interpreter, save-state and PsyQ unit tests pass on Linux.
- **Not run:** the game itself (no disc in the cloud). Worth a look on the PC: lit characters and fog/depth-cue shading.

## 2026-12-18: GPU rendering by default, widescreen included; First Boot's black screen on Android (branch claude/project-thread-4mqa8q)
- **Asked:** on an Odin 2 Portal, 2x internal resolution ran well below 30 fps (16:9, which the GPU path didn't cover); the screen went black after picking the disc in First Boot; and the GPU should draw by default, the CPU only if the player picks it.
- **Changed:** the GPU replay draws the wide buffers too (Vulkan, GL, GLES), honours Supersampling, and is on by default; Settings > Video "Renderer" GPU / CPU (live, six languages). In widescreen the unseen 4:3 high-res copy is no longer drawn. First Boot's disc check reads only a remembered verdict; the 18 s hash runs in the background after mounting. Details: `docs/notes/hardware-renderer.md` (increment 4), `docs/android.md`.
- **Evidence:** On the Odin 2 Portal (Adreno, 2x, 16:9, new game, speed max, `PS1_PROFILE`): GPU 9.2-14.5x real time, 1.2-1.8 ms of game thread per VBlank; CPU (`PS1_GPU_REPLAY=0`) 1.7-3.4x in the same scenes (8.9x in the menus before them), 5-9.6 ms. On the PC (RTX 5080), Wine Cellar flat out: CPU 3.6x (`runs/20261218-234638-regress-perf-field-max`), GPU 15.7x (`runs/20261218-234546-regress-perf-field-max`). `hr_gpu_test` matches the CPU exactly without semi-transparency on Vulkan and GL, 4:3 and wide; with it, stacked layers differ by a few 8-bit steps. First Boot on the Odin, no disc set: picking the .bin returned to the menu, next page showing, within 1.5 s (was black for the ~18 s hash). After merging PR 20: 14 affected checkpoints pass (16:9, 2x, settings, First Boot, pgxp-wide), affected unit tests 434 pass. Full regress 86/86 was on the build before the review fixes.
- **Testing rule (user, 2026-12-19):** run only the tests a change can affect, not the full suite for every change or deploy.


## 2026-12-12: Linux build in WSL on the user's PC (unit tests pass; regress not run yet)
- **Evidence:** Ubuntu 22.04 / WSL 2 / WSLg, 32 cores. Clone of main 2803a7b in `~/it` (ISO/ and extracted/ linked read-only, game_assets/ copied). GCC 12 + SDL 2.32 from source, 609/609 steps; ctest 1950 passed, 2 skipped, 2 disabled. Smoke `runs/20261212-003119-wsl-boot` (WSL clone): title screen (NewGame / Continue / Config), disc verified as a good dump; Vulkan on llvmpipe (no WSL GPU driver in 22.04's Mesa).
- **Fixed (merged):** smoke/regress look for `ItinerantTale` without `.exe` on Linux; `android.py fetch` on Python 3.10; CMake refuses SDL < 2.26 with advice; docs/linux.md Ubuntu 22.04 recipe. The user's `~/.bashrc` had a broken .NET PATH line (line 118), which the user removed.
- **Open:** the full regress needs `python3.11` in WSL (user install, sudo). Then the real-Deck check.

## 2026-12-12: Geometry row says Modern / Classic; Classic checked against the PS1 (branch claude/project-thread-24gsai)
- **Asked:** the user found Classic (Original) geometry "not very wobbly" and wanted it authentic, not exaggerated, and wobble opt-in.
- **Finding:** Original is accurate. Measured on the PC (Wine Cellar camera pan, 4:3, shots every 2 VBlanks; runs `20261212-090905-regress-wob-A-1x-orig`, `-090930-...-B-3x-orig`, `-091016-...-C-3x-clean`): at 3x, Original is 97.2% pixel-identical to the same frame's 1x VRAM picture (mean diff 0.32/channel), Clean 69.2% (3.35). Original vs Clean differ on ~5% of the screen per frame. Vagrant Story's small room polygons and low-contrast textures leave little to warp; no extra wobble added (user's rule). Crops/GIFs: `runs/wobble-check/` on the PC.
- **Changed:** the row's values now read Modern (default, unchanged) / Classic via `common.modern` / `common.classic`; help texts in all six languages; `[video.geometry]` strings removed. settings.toml still writes `clean` / `original` and now also reads `modern` / `classic`.
- **Evidence:** `check_strings.py` 0 problems; unit test `SettingsMenu.Geometry` updated (CI runs ctest).

## Merge, 2026-12-12: all open PRs (1, 4, 5, 6, 7, 8, 9, 10, 11) into main
- **What:** the user asked to merge every open PR. Merged in order 4, 6, 7, 8, 1, 9, 10, 5, 11 (11 = PR 10 + PR 5 cherry-picked + Settings play-test fixes).
- **Conflicts resolved by hand:** `vs_menubar.cpp` (PR 6's per-release addresses + PR 10's Bestiary row): the Settings row runs on every release whose addresses ported; the Bestiary row stays USA-only (`barCount()` is 1 elsewhere, item 10 only). Settings rows: Video keeps Downsample, Second screen and Hide minimap; Motion drops the 240 Hz ratio row (PR 11) and keeps PR 6's PAL 50 Hz row. `dual_screen` help is PR 11's short line; `hide_minimap` help kept. PROGRESS/CMake/test files: both sides kept.
- **Evidence (cloud, Linux, no disc):** full build incl. ItinerantTale; ctest 2015 passed, 0 failed (2 skipped need a disc); `check_strings.py` 0 problems; guard 0.
- **Not run (needs the disc, on the PC):** full regress, smoke on EU/FR/DE/JP (Settings row via ported addresses, no Bestiary row), the `generated/SLES-*.toml`/`SLPS-*.toml` files were text-merged (PR 6 and PR 9 both regenerated them): rerun `port_release.py --all` and check for a diff. PR 1, 4, 5 and 7 each asked for a Windows regress/review before merging.

## 2026-12-10: PAL discs pass LibCrypt; JP menus in the disc's font (branch claude/project-thread-d2andc)
- **What:** LibCrypt emulation (`runtime/cdrom/libcrypt.h`: `.sbi` or the release's key; GetlocP skips modified sectors); keys EU 0x1FC1, FR 0x5917, DE 0xE076 found from each disc's own check (unique checksum match). COP0 debug registers now survive callback/IRQ returns; GetID completes with INT2 and the region letter. JP: `configs/jp_text_codes.txt` (2,011 glyph codes, transcribed from contact sheets) + `runtime/ui/jp_disc_font.h` decode the disc's 12x11 font at run time for the menus. Built on PR 2's Japanese UI branch (merged in). Notes: `docs/notes/libcrypt.md`, international.md section 8.
- **Evidence:** before the PR 2 merge, full regress interp `-j 2`: 86/86 in 889 s. Unit tests 1926 passed (with PR 2). Smokes: EU (`runs/20261210-172706-lc-eu4`), FR and DE (`runs/20261210-172958-lc-*`) show the opening dialogue in English/French/German after NOW LOADING; before, EU looped on MAP177 at NOW LOADING. JP Settings in Japanese with the disc's glyphs (`jp-font6`).
- **Build note:** an existing build dir keeps `PS1_LANG_CODES` cached without `ja`: `cmake -U PS1_LANG_CODES build/game`.
## Bestiary, 2026-12-12 (branch claude/project-thread-uyrx7m, on the dual-screen branch)
- **What:** COMMAND menu BESTIARY row (vs_menubar.cpp now has two extra rows), Bestiary screen (runtime/ui/bestiary.h), Analyze noticed from `vs_ActorStats.isAnalyzed` each VBlank and kept in the save's unused kill-flag words (bestiary_host.cpp), second-screen Bestiary tab with < > arrows. Strings in all six languages.
- **Evidence:** Linux unit tests 1940/1940 (new Bestiary.*, SecondScreen.Bestiary*, VsMenubar.TwoBars*); USA disc check (cloud session over Ben's folder): MON.BIN has 78 entries whose kill-flag ranges all end by 255; 168 ZND subtypes, none with differing stats between zones; subtypes up to 268. Not yet run on Windows.
- **Next:** Windows build + smoke (row, screen, Analyze, save/load, PS1_DUAL_SCREEN=window page).

## Loop state (read first; updated by every loop run, see docs/loop-runbook.md)
- **Runner (changed 2026-12-08 ~20:50 UTC, user decision):** the scheduled task `itinerant-loop` is **paused**. The loop runs again as a single `/loop` in one main session that reports progress in its own thread (the user found per-run sessions too hard to follow). The main session holds `.git/itinerant-loop.lock` while it merges the last workers; any old run session woken by an agent finishing must only file the report and stop. After those merges, testing pauses until the user restarts the loop.
- **Handoff to the next main session (2026-12-09 ~07:00 local).** Start it with `/loop` (single thread). This session merged 79-93 overnight; nothing is in flight (no workers running, no unmerged worker branches except the held model-replacement branch `worktree-agent-a714c08521d533f30`, still on hold).
  - **Unit tests:** build with `cmake --build build/tests --target ps1Runtime_tests` and check the binary is newer than the merge. Main is at 1810 tests, regress 70 checkpoints (interp).
  - **Waiting on the user:** sound listening test; bug-report playtest; a scene for framebuffer-effect differences; HUD hiding in the filter preview (Questions for the user); the HUD/UI-resolution item rewrite-or-drop question (asked in chat 2026-12-08, no answer).
  - **Performance:** shadow pass now K banded workers (merges 89-90); next ideas in docs/notes/performance.md (handheld numbers, spell-effect fight, movie); the notify-cost change was measured and not merged.
  - **On hold (user):** FSR, the JP/FR/DE disc bring-up, HDR (dual-screen resumed 2026-12-11) (translation and text work resumed 2026-12-10; model replacement resumed 2026-12-09).
- **Merge note:** pull with `git pull --rebase=merges --autostash origin main` after merging (plain `--rebase` flattened merge 51). Merges 53-55 (rumble, player position + disc errors, ECM lazy open) landed 2026-12-08 ~19:00-20:10 UTC; Merge 56 (runtime MPD rooms) 2026-12-08 ~20:35 UTC; merge 57 (MPD depth + near clip) ~21:45 UTC: its worktree `agent-a9284b6b22f4b2962` has its junctions removed but is still locked by a live claude.exe (pid 51944); remove it and delete its branch on a later run. Worktrees of merges 53-56 unregistered and branches deleted; empty dirs `.claude/worktrees/agent-a33fc1912fe986dad` and `agent-ae64424ddc3b9c2cd` were still busy on the next run too (held by a process): retry later.
- **Cleanup backlog:** about 23 merged agent worktrees left in `.claude/worktrees/` (6 more removed 2026-12-08 ~18:32 UTC; 117 GB free on C:). They hold submodules, so after removing the junctions use `git worktree remove --force`, on clean merged ones only. `worktree-agent-a5df2a9b4911e1d5d` skipped: its `game_assets/` is a real directory, not a junction. About 28 unmerged worktrees are 37-48 h old. Keep removing a few per run, junction-safe; skip any touched in the last 6 h or dirty (in-flight agents have no commits yet and look "merged"). `runs/` has 3788 dirs, none older than 3 days yet.
- **Next ROADMAP items (2026-12-09):** most open items wait on the user (above). Loop-able: widescreen leftovers in its audit line, BFI/Classic Framerate regress pacing check (needs a quiet machine), glow weapon-trail in motion and GL/GLES smoke, handheld performance numbers.

## Feedback from the user (loop runs read this first; newest first)
- **2026-12-11 ~21:50 UTC, dual-screen hold lifted:** "Start building dual screen support". Then: the bottom screen shows the **map and status to start** (menus and battle gauges stay on top); "add the ability for PC builds to show the second screen using a debug flag" (PS1_DUAL_SCREEN=window); "add a button to the second screen to swap between the map view and your currently equipped weapon's status screen" (Map / Weapon tabs).
- **2026-12-10 ~12:15 UTC, Linux build hold lifted:** "Make the linux desktop build (that will let this work on Steam Deck, right?)". The goal includes the Steam Deck (SteamOS, Gamescope at 1280x800, Steam Input). Done on branch `claude/project-thread-nnsm8k` (see the entry below); open steps are the WSL regress and a real-Deck check.
- **2026-12-10, translation and text work resumed:** "Also resume work on the translation and text portions of the roadmap." Lifts the 2026-12-08 hold on translating the port's own text and on the text dumper/rebuilder (fan translations). Still on hold: the JP/FR/DE disc bring-up (International releases), FSR, dual-screen, HDR, the Linux build.
- **2026-12-09 ~21:00, texture AND model replacement resumed:** "Actually you can resume work on the texture and model replacement code. I have to go away for a bit so that should keep you busy." This lifts both holds (texture packs, and model replacement held since 2026-12-08). Still on hold: FSR, non-English work (English PAL excepted), dual-screen, HDR, the Linux build.
- **2026-12-09, texture packs ON HOLD (whole texture/model replacement item):** "Didn't we put texture packs on hold? Do so until I say otherwise." Only the model half had been on hold; merge 114 (pack ordering) had already landed. Stopped the save-state fix worker; its unfinished work is on branch `worktree-agent-a24b79215879a494a` (unmerged). Don't dispatch anything about texture packs, dumpers or replacement until the user says so.
- **2026-12-09, Ashley's First Boot still (after merge 107):** the hair is right: the game's Ashley really has odd long strands. But he still looks wrong: textures look incorrectly scaled/rotated in various places, and the face still doesn't match the game. Next: compare our UVs/CLUTs per face against the game's own GP0 packets for Ashley (a close-up in-game render, e.g. the Status screen), not against our own check render.
- **2026-12-09 ~14:30: First Boot filter as one picker.** "For Filter selection put Sharp/Smooth/Scanlines/CRT/LCD into a single selector, like the Signal one with the left/right arrows. Much less clutter onscreen." Then: "Do the same for Integer/Fill Screen." Then: "When CRT is the filter, show the Bloom selector as well. Lower the default bloom value for the CRT filter. It's a bit too bloomy at present." (Phosphor glow default 0.3 -> 0.15.) Also (earlier): "Aspect ratio should be a second adjustable option on the Scaling page."
- **2026-12-09 ~13:45: First Boot condensed.** From the 12-screen list (0 Game files, 1 Display, 2 Scaling, 3 Screen filter, 3b CRT curvature, 4 Video signal, 5 Confirm/cancel, 6 Storage chest, 7 Brightness, 8 Volume, 9 Controller check, 10 Ready): "Drop the following screens from First Boot, they are unnecessary and can be changed later if they user prefers: 1 5 8 9 10. Merge screens 3 and 4 together into one." Result: Game files (only when no disc), Scaling, Screen filter + signal (+ curvature when CRT), Storage chest, Brightness (ends with Start the game). The held window-size/aspect branch (`worktree-agent-ada40544d1e8c4d5b`) is not merged: window size lived under Display, and an aspect page was not in the user's list.
- **2026-12-09 ~12:40: door and zone fades stay at their default speed.** "No keep the fades their default speed. They're cinematic and I have no desire to speed them up." The load turbo must never cover the fade-out/fade-in steps (1, 2, 4); only the black loading step 3 and disc reads. No "fast fades" option.
- **2026-12-09 ~11:10: weekdays 07:00-16:00 are unattended too.** "I'm at work from 7-4pm so you can treat those hours as free to maximize workers and heavily tax the resources" (every weekday). Recorded in CLAUDE.md with the weeknight window.
- **2026-12-09 ~07:45: Linux build added to ROADMAP, on hold.** "Add it to the roadmap but put it on hold until I say so." Item at the end of Phase 2 (WSL build/test, real-hardware check, AppImage and CI proposed). Don't dispatch any part of it.
- **2026-12-09 ~07:15: Fast Forward in the Controls list; R3 remappable; no fast forward in Settings.** "Add Fast Forward to the remappable controls list. Make R3 able to be remapped (and disable fast forward on the whole settings menu, nobody needs to FF during that menu)." Dispatched.
- **2026-12-09 ~07:00: filter preview background.** "HUD doesn't have to be hidden but it would be nice to hide the menu." Use a copy of the framebuffer taken before the COMMAND menu opens as the preview's background. Dispatched.
- **2026-12-08 ~23:15: never auto-select the Generic button icons.** The user's 8BitDo (XInput, Xbox layout) showed the Generic set. Any pad whose layout can't be determined gets the Xbox set. Generic stays available only as a player choice, and players get a config option to override the detected set (auto / xbox / playstation / nintendo / generic). Added to the running controller-support worker.
- **2026-12-08 ~23:00: on hold until the user says so:** FSR frame generation; all non-English work (Japanese/French/German discs, translating the port's text, the text dumper/rebuilder and fan translations; the English PAL disc is not held); all dual-screen work; HDR. Marked ON HOLD in ROADMAP. Also: weeknights 22:00-06:00 are unattended, so CPU use can go high then (CLAUDE.md).
- **2026-12-08: CONFIG kept.** The CONFIG label (merge 70) "looks definitely better than Settings did, so we'll keep it." Done; the narrow g is accepted.
- **2026-12-08: title SETTINGS label looks off.** The "ngs" letters are visibly squashed and don't match the others; use "Config" instead (fits without squashing). Dispatched: CONFIG label, f cut from the game's e, g scaled uniformly from G.

## Questions for the user
- **General PS1 framework (2026-12-09; plan `docs/framework-plan.md`):** (1) one repo (`framework/` + `games/`) or a separate framework repo? (recommended: one repo until a second game boots); (2) the framework's name; (3) which second game to prove it on (your own disc); (4) *answered (user, 2026-12-09):* wait; the refactor comes after everything else is done. Don't start any step of it until then.
- **Controls labels (2026-12-09, merge 112):** (a) hide the "Unused" row (L3: the game never reads it)? (b) Start and R3 do the same thing in the game code (first-person look), but the rows say "Free-Look" and "First Person"; give both one label?

- **Text-pack auto-wrap overflow (2026-12-08; `C:\tmp\textwrap.png`, local, last frame):** when a translated line wraps to more rows than its balloon holds, the extra row now falls below the balloon (with a warning; `tools/text_wrap.py check` flags it). Should the runtime move the overflow onto a new page (an extra button press the original script never had), or keep it as the pack author\'s job to shorten?
- *Answered (disk, 2026-12-08):* prune merged and stale worktrees and old runs routinely, not urgently; check free space before dispatching (now in docs/loop-runbook.md step 2).
- **Sound (2026-12-07):** please listen to `C:\tmp\sfx_compare\` (README.txt). Do the fight and Wine Cellar "after" clips fix the glitches and wrong effects you heard?
- *Answered (releases):* a cached interpreter on every platform; no game code ships. Fast forward is capped at 8x.
- **International releases (2026-12-07; design `docs/notes/international.md`):**
  1. Bring up EU English first, or Japanese first?
  2. One exe holding every release the player has supplied (about 80 MB for all five, slower builds), or one release at a time?
  3. On the Japanese disc: its own button convention (Circle confirms), or always the global Confirm/Cancel setting?
  4. Japanese host text: a bundled open-licence pixel font (Ark Pixel, SIL OFL), or glyphs from the game's own font on the disc?
  5. Until native speakers review the translations: show them tagged as machine-translated, or hide them?
  6. Translate the debug menu too, or keep it English?
- **Hardware renderer / widescreen (2026-12-07; design in `docs/notes/hardware-renderer.md`; first increment `C:\tmp\hwr_first.png`):**
  - *Answered:* 4:3 cutscenes switch with a hard cut. Every cutscene off the default camera angle goes 4:3; scripted moments at the default camera stay widescreen.
  - *Answered (dither):* three choices in Video settings: Original, High-res dither, True gradient (see ROADMAP "Smooth gradients").
  - *Answered (effects):* the map fade, cutscene glow and menu crossfade at 1x are fine for now.
  - *Answered (HUD):* in widescreen the HUD moves to the screen edges with the same outer padding as in 4:3 (ROADMAP "Widescreen UI layout").
- **Snowfly Forest map (2026-12-07; `C:\tmp\forest_map.png`, local):**
  1. Letters only (as built), or lines too? Lines would cross the screen because maze links don't follow the room layout.
  2. When linked rooms sit edge to edge, both letters land on one spot (one "B" between them). OK?
  3. Should exits leaving the forest get a mark?
- **Settings menu (2026-12-07; `C:\tmp\settings_menu.png`, local):**
  1. Is △/F1 on the title with a "△ Settings" hint OK, or should there be a real fifth title-wheel row (needs a wheel rewrite plus new title-font art)?
  2. Should settings forced by env vars or the command line show as locked rows?
- **First Boot menu (2026-12-07; screenshots `C:\tmp\first_boot.png`, local):**
  1. Should menu choices in settings.toml override hand edits in controls.toml (as now)? The command line and env still beat both.
  2. Filter page "no default": should the cursor start on nothing (the first press only highlights), or on the top row with nothing marked chosen?
  3. Should the menu's look be built from the real game font/frames off the user's disc (game_assets/), with the current original style as the fallback?
- **Display scaling (2026-12-06):**
- **Screen filters (2026-12-06):**
  - Is the LCD look right? It has about 15% grid gaps and is slightly dimmer than the original.
  - Should F3–F6 be rebindable in controls.toml?
  - The CRT mask, glow and brightness boost (1.25, which slightly clips highlights) are fixed for now: should they be settings like curvature?
- **Dual-screen layout (asked 2026-12-05): answered 2026-12-11:** map and status on the bottom screen to start (see Feedback).

## 2026-12-11: second screen, increment 1 (branch claude/project-thread-awp755)
- `runtime/ui/second_screen.{h,cpp}`: HP/MP/RISK on top, Map / Weapon tabs (tap or click), the area map from SMALL/SCENnnn.ARM (visited rooms by vs_main_mapStatus.roomFlags via vs_main_locationZoneMapIds 0x8004F0CC, current room green) and the equipped weapon (vs_UiWeapon at stats+0x3C: name, category, damage type, DP/PP, STR/INT/AGL, class and affinity). Canvas 320 wide, height from the display's shape (Thor 1240x1080 -> 320x279).
- `src/second_screen_host.{h,cpp}`: PC second window through SDL's window surface (no second GPU context), `PS1_DUAL_SCREEN=off|auto|window`, `[display] dual_screen`, Settings > Video "Second screen"; Android `SecondScreen.java` (Presentation on the second display, hot-plug). Debug: `PS1_SECOND_SCREEN_DUMP=<png>`, `PS1_SECOND_SCREEN_PAGE=weapon`.
- Evidence: unit tests 2041/2041 on Linux (9 new SecondScreen.*, SettingsMenu.SecondScreenRow); mockups in project files dual-screen/. Not yet: Windows smoke with the disc, the Android build, a real dual-screen device.
- Next: hide the map/status from the top screen (needs the HUD draw map), Ashley's marker on the map, touch menus on the bottom screen.

## 2026-12-11: text packs reach the info line's list rows and the save/load screens (branch claude/project-thread-zriir7)
- **Why:** the user picked "Text the packs still miss" (2026-12-11); this verifies and extends d55d2b1 on its branch (not merged to main).
- **Fixes to d55d2b1:** `vs_text_info` sat on 0x800FFBC8, a caller-side helper that never gets the message; the setter is MAINMENU 0x800FFC04 (memcpy 96 bytes to 0x8010231A, then `setTextBox(7, 0x80102318)`; checked with disasm). `PS1_TEXT_COVERAGE` was written only at exit, but smoke/regress kill the game, so no run ever got a file: first sightings are now appended and flushed at once, and a folder value gives one file per process (parallel regress).
- **New:** the scroll lists (MAINMENU builder 0x801005E0, driver 0x80100A5C, found by a mips-analyst pass) hand the info hook a row record whose description starts with `F8 00`: the key is also tried after that header and the rebuilt line keeps it. Memory-card screens (rood-reverse `memcard.h`, static in TITLE and MENU7): `printString` (TITLE 0x8006B364, MENU7 0x801052D0, a0 swapped) and `initFileMenuElement` (TITLE 0x8006AE70, MENU7 0x80104DB8, a3 swapped when at most 31 bytes, its 32-byte field). `tools/text_coverage.py` merges coverage files against a pack (ids only). Release ports regenerated with `port_release.py --all` (the new hooks are USA-only, like the other text hooks).
- **Evidence:** unit tests 1920 passed (+5 VsTextHooks: row header, card message, card label limit, live coverage append, per-process file). Coverage pack `test-all` (4344 strings), regress `-j 6` with the pack, all passed: 14/14 (runs `20261211-1237*`), 6/6, 3/3, and 6/6 from the card (`--no-state`, `20261211-1248*`). Merged coverage: info hook 5 strings before the row fix, 12 after; card hook 19 strings (MCMAN slot labels, "select slot", "game saved", "new save data", "overwrite", map names). Screens I looked at (contact sheets from a `shots = 30` config copy): every-submenu's info lines now show tags (#M436, #M459) where "Choose items to equip." and the map/manual descriptions were English; chest item descriptions show #I224/#I216; the title LOAD and in-game save screens are tags throughout (#M34, #M36, #M74, #M51, #M52, #M44, #M65).
- **Still English:** the small uppercase ASCII labels drawn by `vs_battle_renderTextRawColor` (STATUS, INFORMATION, CAUTION, PLAY TIME, CHEST: NORMAL, GADGET BAG and the column heads, STRENGTH/INTELLIGENCE/AGILITY, R.ARM ... GOOD, SWITCH/CANCEL/END, MAP/SAVE/CLEAR/TIME); texture art (NOW LOADING, NO DATA/NEW DATA, BATTLE MODE, title menu, HUD). ROADMAP increment 4. Not yet covered by a run: a real fight's damage/status messages, shops/workshop, the map screen.
- **Regress without a pack:** `-j 6` 86/86 (998 s), on the final build, no other game copies running from this session.

## 2026-12-10: Linux desktop build, packages and CI (Steam Deck target)
- **What:** the desktop target builds on Linux. Only one source fix: `main_host.cpp` included `SDL_syswm.h`, whose Xlib macros (`None`, ...) broke the port's enums; it is only used on Windows, so the include is Windows-only now. Root `CMakeLists.txt`: `enable_testing()` (ctest from the build root), static libstdc++/libgcc and `RPATH=$ORIGIN` on Linux, and `IT_SDL2_SOURCE_DIR` to build SDL2 from source and ship it. `tools/package_release.py linux [--appimage]` writes a portable tar.gz (`play.sh`) and an AppImage (`installer/linux/AppRun`: data folder `~/.local/share/ItinerantTale`, links to the image's `configs/ assets/ generated/`, sets `PS1_INSTALL_ROOT` and `PS1_CONTROLS`). New `.github/workflows/linux.yml` (Ubuntu 22.04, GCC 12: build, unit tests, both packages as artifacts); release.yml drafts the Linux packages too. Guide with Steam Deck notes: `docs/linux.md`.
- **Evidence (Ubuntu 24.04 container, no disc):** GCC 13 and GCC 12 builds clean; ctest 1942 passed, 0 failed (2 skipped need a disc, 2 disabled). Package: the exe needs only glibc and libGL; the shipped `libSDL2-2.0.so.0` only libc/libm (X11, Wayland, Pulse, ALSA, udev dlopened). The AppImage (5.5 MB) starts in Xvfb at 1280x800, goes full screen with integer scaling, falls back to OpenGL (no Vulkan surface in Xvfb) and shows First Boot's Game files page on the data folder's `DISC/`.
- **Open:** the full regress in WSL against the local disc; a real Steam Deck run (Gaming Mode, Steam Input, frame pacing, CPU headroom). ROADMAP item split accordingly.

## 2026-12-10: host text caught up in fr/it/de/es; Settings Language row (branch claude/project-thread-c5ahk3)
- **What:** the 100 ids added while translations were on hold, in French, Italian, German and Spanish (machine, `review = "machine"`); two stale First Boot texts and the "4:3 cutscenes" row refreshed. `check_strings.py` fails on a missing translation again. New `tools/sync_lang.py` (lays a translation out like en.toml, merges new ids). Settings > System > Language (first row): "Automatic: <disc language>", then English, Français, Italiano, Deutsch, Español; live; `[ui] language` (`auto`); `PS1_LANG` still wins. Its help adds "<language> is a machine translation, not yet checked by a native speaker" while that applies (design doc: tag unreviewed text). `trn`: French counts 0 as singular.
- **Evidence (cloud session, Linux, menu/strings tests only):** the UI sources plus test_menu, test_strings, test_controls_menu, test_texture_packs_menu and test_settings built with g++ against SDL2: all pass except 3 First Boot stills tests that need the real stills renderer (stubbed there). Fit checks (`layoutProblems`) now also run the Controls and Texture packs screens in every language; they caught 4 overflows (fr/es "button prompts follow" rows, it/es prompt bar on Video, fr Controls help), fixed by shorter wording. `main_host.cpp` syntax-checked only. Not run: the Windows build, full unit tests, regress, screenshots.
- **First Boot language page (user, 2026-12-10: "a language picker as the very first screen, have it a text string that fades the phrase ... between all of the currently supported languages"):** Page::Language before Scaling and before the game-files page; `FirstBootMenu::welcomeAt` (3 s per language, 0.4 s fades), `strings::textIn`. First Boot is now 5 pages; the two First Boot regress scripts start with `confirm`. Offscreen render (Linux, `drawView`): `/mnt/project-files/translation/language_pages.png`.
- **Japanese (user, 2026-12-10: "Do both. Use Open Pixel for people without a Japanese disc or no disc, but use the disc font if a Japanese Disc is present"):** `assets/lang/ja.toml` (349 ids, machine). Bundled font: M+ BITMAP FONTS 10-dot (`third_party/fonts/mplus/`, free licence) instead of Ark Pixel, whose download hosts the cloud session couldn't reach; `tools/make_cjk_font.py` converts it, CMake embeds it. Menu: CJK glyphs on a 10 px pitch, Japanese line breaking with kinsoku, `setCjkGlyphs` to swap in a disc font. Unit tests: Japanese glyphs, the disc-font swap, Japanese wrapping; every fit test in ja passes. Offscreen render: `/mnt/project-files/translation/ja_pages.png`. Not done: the JP disc's own font (needs the disc).
- **Next:** on the PC: build, unit tests, regress (incl. `first-boot-aspect-*`). The JP disc font is in PR 6. **2026-12-11, user: "M+ 10 dot is fine. Ship it."** (bundled Japanese font approved; PR 2 merged).

## Merge, 2026-12-10 (129): shp-wep-field's character pose log line gets its own cap
- **Cause:** the mannequin was drawn in every run, but a save state taken at a slightly different vsync moved the first pose one picture later, after the room groups had used up the shared 60-line `modelInst_` log cap. No "character ... bones posed" line was logged, so the checkpoint failed from 2 of 3 fresh states and passed only from the card.
- **What:** in `GPU::charPoly` (`ps1recomp/ps1Runtime/src/gpu/gpu.cpp`) the character line now has its own 60-line counter. Log output only: no replacement logic changed. Note in `docs/notes/model-replacement.md`. The worker's reviewer pass found nothing beyond that one static counter.
- **Evidence:** fix d763bbf (worker commit d5de25f, merged as e4f28f5; `pull --rebase` flattened the merge, same tree); guard 0. Unit tests 1909 passed, 2 skipped (binary built 07:08:35, after the merge). `test_mpd_model.py` OK (9), `test_regress_states.py` and `test_disc_corruption.py` OK. Worker: 9/9 fresh-state runs passed with `--strict-state`. Regress interp `--build -j 6` 86/86 (328 s) with no other game copies running; perf-field passed this time (25 s). shp-wep-field (`runs\20261210-072029-regress-shp-wep-field`): stopped early at 24.0 s with every stop condition met; census nothing notable; 32/34 shots non-black. Its log shows `character df3a1781... 21/24 bones posed` from vblank 15, then WEP 95860e76 matched (3 bones); vblank 600: 10998 model instances drawn, 0 polygons without a transform. I looked at `hires_00300.png`: the mannequin stands posed among the checker-room pillars at 3x, with the HUD and BATTLE MODE showing.
- **Open:** this regress reused cached save states, so the fresh-state case is covered only by the worker's 9/9.
## 2026-12-10: start-up no longer waits for the ECM index (branch `claude/project-thread-9jrvbg`, PR)
- **Cause:** merge 55 made `VirtualFs::loadDisc` lazy for ECM, but start-up still waited for the whole index: the game-files probe (`checkGameFiles`, run on DISC/, the saved path and the default, and on an explicit disc in interactive runs) calls `getTotalSectors()` and reads the volume's last sector to reject truncated dumps. The CD controller doesn't use the size (`GetTN`/`GetTD` are fixed), so nothing to change there.
- **What:** `checkGameFiles(..., EndCheck::IfSized)` takes an image that is still sizing itself (ECM, `!resolved()`) on its identity alone (`deferred`), and start-up's two calls pass it. Truncated/damaged ECM is still reported by the background verifier's on-screen notice (verify on, known dumps) and by VirtualFs on the first failed read. The First Boot game-files page keeps the full check (`EndCheck::Always`, default).
- **Evidence (Linux container, synthetic 319151-sector disc as a 690 MB ECM, no game data; probe + loadDisc + read sector 16):** before 145-226 ms warm, 297-344 ms with the page cache dropped; after 0.5-2.6 ms warm, 5.6-6.3 ms cold (probe `deferred=true`). Unit tests: all pass (two new: `IfSizedStillChecksTheEndOfASizedImage`, `EcmEndCheckWaitsOnlyWhenAskedTo`). Not run here: the Windows build of `main_host.cpp` (it doesn't compile on Linux: X11 `None` macro, pre-existing), regress, and a timing on the user's real ECM. Do those on merge.

## Merge, 2026-12-10 (128): room polygons look 6 VBlanks back for their corners; dumper writes room_<key>.gltf
- **Cause (Snowfly wedges, second):** the GTE capture kept a projection 3 VBlanks, but a slow picture in Snowfly 40:0 takes 3-5 VBlanks from build to draw, so early polygons' corners had expired, `roomPoly` found under two and left them to the original (about a fifth of ~340 pictures at 3x, pack on only; none with packs off). One-corner refusals over 75 pictures: 1344 -> 0.
- **What:** `roomPoly` retries a polygon it did not find with a 6-VBlank window (`gtecap::kRoomAge`); every other caller (`primDepth`, character posing) keeps 3 (a global longer window broke posing). The worker's reviewer pass found no blocker and narrowed 12 -> 6. Dumper (`tools/dump_models.py`, `mpd_model.py`) writes `rooms/room_<key>.gltf` / `.bin`, the name the runtime loads (docs/texture-packs.md: copy as-is); `ROOM_SWEEP_SHOT_EVERY` in `tools/room_sweep.py`.
- **Evidence:** merge 15c91af (ROADMAP conflict: both lines kept); guard 0; `test_mpd_model.py` OK (new `DumpName`); unit tests 1909 passed, 2 skipped (binary 06:31:38, after the merge; new `RoomPolygonDrawnAfterAPicturesBuildTimeIsStillReplaced`, fails with the old window); regress interp `-j 4` 85/86 with a worker running: perf-field timed out again (third time in four merges, each time passing alone), pgxp-wide-cellar-16x9/21x9 passed only from the card; all three PASS rerun alone with `--strict-state`. Contact sheet `C:\tmp\snowfly_flash.png` (I looked: pictures 3524 / 4019 / 4099: pale and yellow wedges before, none after, after matches the original).
- **Open:** `shp-wep-field` fails about half the time from a freshly made save state (character never posed), also without this change; a worker is on it. perf-field's timeouts under a loaded `-j 4/6` regress are worth a look if they continue.

## Merge, 2026-12-10 (127): dumped room vertex colours keep the game's over-neutral light
- **Cause:** `tools/mpd_model.py` clamped `COLOR_0` (polygon colour / 128) to 1.0, but the GPU modulates texel * colour / 128 and 8-12% of a room's red values are 129-255 (torch-lit patches), so replaced rooms came out pale and green. RAM colours match the disc (no run-time re-lighting); texel scaling and `rasterModel` modulation were already right.
- **What:** the dumper writes colour / 128 unclamped (up to 1.99; 1.0 neutral for artist packs); reload check unclamped. Dumper only, no GPU change, no review needed. Existing dumped packs need a re-dump.
- **Merge:** conflicted with merge 126 in the two test files and ROADMAP (the worker branched before 126); both sides kept, `writeGroupedRoom` takes texAlpha then vcol and texel. A lost ROADMAP line and a shifted test argument fixed in the follow-up commit.
- **Evidence:** merge ebeea03 + follow-up; guard 0; `test_mpd_model.py` OK (new `VertexColour`); unit tests 1908 passed (binary after the follow-up). Runtime unchanged since merge 126 (`git diff 765482e -- ps1recomp/ps1Runtime` empty), so 126's regress stands; the worker's regress on its branch `-j 4` 86/86 and the post-merge `-j 6` run 86/86 (407 s). Lit-area warmth R/G original / before / after: Wine Cellar 1.456 / 1.403 / 1.459, Wine Guild Hall 1.565 / 1.443 / 1.558, Snowfly 1.016 / 0.996 / 1.015. Contact sheet `C:\tmp\room_colour.png` (I looked: Wine rooms orange again, matching the original; Snowfly unchanged).
- **Seen:** one Snowfly 3x picture (vblank 4278) with pale wedges in the worker's 75-VBlank filmstrip; a worker is chasing it, with the dumper's `<key>.gltf` vs `room_<key>.gltf` name mismatch.

## Merge, 2026-12-10 (126): semi-transparent room meshes blend with the PS1 modes
- **What:** `tools/mpd_model.py` splits materials on command bit 1 and writes `extras.ps1_blend` (0-3, page ABR); the runtime blends room-mesh texels with alpha below 192 (STP, as native) using the 5-bit PS1 equations, depth-tested without depth writes. Two-pass carry over meshes: every carried group's opaque meshes, then all blended ones. Glow groups (e.g. Wine Cellar 4-7) are replaced when every mesh of the group blends; old packs (no flag) keep the original drawing glows. glTF `alphaMode` BLEND without the flag = ordinary alpha blend (rooms only). Blend applies only to room meshes: weapons and characters keep holes below 128 and the game's fade.
- **Review (Opus):** should-fix BLEND applied to characters/weapons (fixed: rooms only); should-fix blended pixels overwritten by later opaque groups (fixed: mesh-level two-pass carry; mid-picture groups and native/character draws over a nearer glow documented as known limits); nits: diagonal crack under the edge-ownership rule, STP cutoff, `ps1_blend` parse (all fixed).
- **Evidence:** merge 765482e; guard 0; `test_mpd_model.py` OK; unit tests 1906 passed (binary 04:35:53, after the merge); regress interp `-j 6` 85/86 with the room-colour worker running: perf-field timed out and shp-wep-field passed only from the card; both PASS rerun alone with `--strict-state` (25 s each). Contact sheet `C:\tmp\room_glow.png` (I looked: Wine Cellar candle glow gets the original's soft halo; Wine Guild Hall shaft sits over black, so before/after are identical there).
- **Seen, separate:** every replacement room is paler and greener than the original (before and after alike), losing the warm torchlight; a worker is on it.

## Merge, 2026-12-10 (125): Snowfly Forest stray wedges over the replacement room
- **Cause:** not back faces, near-plane or CLUT rewrites (room in RAM vs disc: CLUT, command byte, vertex colours identical for all 1147 polygons). The wedges were the game's own polygons drawn by the original rasteriser over the replacement foliage, because `roomPoly` left them to the original: (1) the GTE capture table (direct-mapped, 16384 slots) lost about a tenth of a picture's screen words, so polygons with <2 corners found were refused; (2) a corner word taken by another model landing on the same pixel refused the whole polygon.
- **What:** capture table 131072 slots with a murmur finaliser (8 MB static .bss, untouched with packs off; no per-frame clear, entries age out); a foreign corner word is skipped only when its state is newer than the room's corners (an older one still refuses, so a character drawn first is never suppressed).
- **Review (Opus):** table sound (no false hits, packs-off cost zero); should-fix: the skip rule could suppress a character triangle drawn before the room (fixed with the snap-id ordering guard + test `AnOlderForeignCornerStillRefusesTheRoomPolygon`); test left capture on (fixed).
- **Evidence:** merge 88af426; guard 0; unit tests 1904 passed (binary 03:34:11, after the merge); regress interp `-j 6` 86/86 (386 s). Worker's 17-picture Snowfly grid: wedges in every third picture before, none after. Contact sheet `C:\tmp\snowfly_wedges.png` (I looked: two bad pictures, original / before / after at 3x: pale and yellow wedges before, after matches the original).

## Merge, 2026-12-10 (124): replacement rooms cull back faces like the game
- **Cause of the 24:2 dark triangle:** the game's room emitter (BATTLE 0x80097388) runs NCLIP per polygon and drops MAC0 < 0 unless command-byte bit 0 (double-sided) is set; a quad is kept if either half faces front. The replacement drew whole groups with all-double-sided materials, so back faces showed.
- **What:** `tools/mpd_model.py` writes per-polygon `doubleSided` (materials split on it); `Mesh::doubleSided` from the glTF material (default false, per spec); room meshes only (`inst.vcol`) cull single-sided triangles with negative screen area (sign of MAC0, checked against the game's NCLIP for both quad halves). Old dumps are all double-sided (unchanged until re-dumped). Debug: `PS1_ROOM_NOCULL=1`, `PS1_ROOM_SKIP_GROUPS=a,b`. Artist note in docs/texture-packs.md.
- **Review (Opus):** ship; NCLIP sign verified by disassembly for triangles and both quad halves, mirrored-node index swap, room-only scope. Nits: per-triangle vs the game's either-half quad rule (documented); no test for the det<0 swap.
- **Left:** a few pale wedge triangles still flash in Snowfly Forest (group 6, camera inside the bushes): not back faces; candidates: a CLUT/page rewrite after load, the game's near-plane handling vs our clip, or the quad rule.
- **Evidence:** merge 7c715af; guard 0; `test_mpd_model.py` OK (5); unit tests 1901 passed (binary 02:20:31, after the merge); regress interp `-j 6` 86/86 (474 s). Contact sheet `C:\tmp\room_cull.png` (I looked: 24:2, Wine Cellar, Snowfly at 3x, original / no culling / culled: the large pale wedge in Snowfly is gone; 24:2 and the cellar match the original).

## Merge, 2026-12-10 (123): replacement-room groups follow moving parts (lifts, doors)
- **Finding:** the MPD group header matrix in RAM (+32, translation +52, a libgte MATRIX) is exactly the GTE R/TR the game draws that group with, written every picture (not a rest-pose delta). Wine Cellar: 46/50 groups carry the camera's state, groups 2-3 their own TR, groups 4-7 are glow billboards. The on-disc "non-identity" groups are all-zero matrices.
- **What:** a room polygon whose GTE state is not the camera's is accepted when its single group's RAM header equals that state exactly (and H/OFX/OFY match); the group draws with that state. A header is trusted only after a polygon's state has equalled it (`hdrOk`), so unwritten disc headers (identity, TR=0) are never used; carried groups use their live header only when validated, else the camera. At a new picture the first polygon becomes the camera only if its state is the unique mode of the validated headers (>=2 agreeing), so a lift polygon that comes first can't become the camera; refusals count once per picture, 200 in a row drop the rule for that room. The overlay depth lookup skips vertices projected with a moving group's state. Glow groups are never replaced.
- **Review (Opus, three rounds):** (1) a lift polygon first in a picture became the camera and stuck; (2) unwritten headers trusted alone would lose most of a room, the escape counted polygons and latched, mode ties; all fixed with tests (`MovingRoomGroupFollowsItsHeaderMatrix`, `MovingGroupFirstInAPictureDoesNotBecomeTheCamera`, `UnwrittenRoomHeadersAreNotTrusted`).
- **Evidence:** merge 44db9ce; guard 0; unit tests 1900 passed (binary 01:50:52, after the merge); regress interp `-j 6` 86/86 (414 s). Contact sheet `C:\tmp\room_moving.png` (I looked: room 24:2 lift, original above, replacement below, 3x, four moments: the replacement platform with Ashley follows the original down; a dark triangle in the replacement's far wall (group 10, static) is a merge-121 per-group drawing artefact, a polygon the game doesn't show, being fixed separately).

## Merge, 2026-12-10 (122): MPD room dumper UV pairing
- **What:** the room dump's scrambled textures had the SHP/WEP cause (merge 109): a polygon record stores the GPU packet's words in order, so the pair at +24 is vertex 0's, +28 vertex 1's, +19/+23 vertex 2's (vertex k takes file pair k+1 mod 3); a quad's fourth pair (+35/+39) is vertex 3's. Checked by UV-vs-space edge-length consistency on MAP009/010/020 (spread 0.10-0.13 fixed vs 0.61-0.73 file order; of 24 quad permutations only (1,2,0,3) wins). Rooms dumped before this need re-dumping. Tools only; no runtime change.
- **Evidence:** merge (this commit's parent); guard 0; `tools/test_mpd_model.py` 3 tests OK (synthetic room: triangle and quad pairing, glTF UVs + reload); `dump_models.py --verify --kinds room` 421 rooms, 0 failures. ROADMAP.md was renormalised to LF in the index by the worker (content unchanged: `--ignore-cr-at-eol` diff is one line). Contact sheet `C:\tmp\room_dump_uv.png` (I looked: Wine Cellar entrance and Snowfly Forest at 3x, original / old dump / fixed dump; the old dump smears, the fixed dump matches the original's barrels, bars, bricks, crates, floor stains and foliage).

## Merge, 2026-12-09 (121): replacement rooms draw only the groups the game submits
- **What:** `tools/mpd_model.py` writes one `group<N>` node per MPD group (whole-disc `--verify` 421 rooms, 0 failures); `Room::groupOf` maps corner triples and edges to groups; `roomPoly` draws a group at its first submitted polygon. Groups seen in both of the last two pictures are drawn at the picture's first room polygon (so late groups don't paint over characters drawn before them); a picture is keyed on GP1 05 display-start changes (`pictureSeq_`), so a minimap/offscreen DR_AREA doesn't split it; with no flips for >4 VBlanks every VBlank is a picture; carry only if the last placed polygon was <=10 VBlanks ago. Triple misses retry edge keys (single group or a known group), else the original polygon draws. Ungrouped meshes draw with the first group (load warning). `findRoomSlice` parses candidates without groups. Old packs draw the whole room as before. Test-room pack regenerated with groups (31 floor, 23 props, 20 walls + ceiling).
- **Review (Opus, three rounds):** (1) late groups painting over characters, scan cost, holes, edge over-draw, dropped ungrouped meshes; (2) carry never happened at the game's 30 fps (picture every 2 VBlanks); (3) mid-picture DR_AREA split pictures, no-flip games lost the room, slowdown turned the carry off. All fixed. **Known limits:** a wall the game just hid can flash for one picture; carry not checked in a cutscene or battle-mode room (the only room pack covers the Wine Cellar).
- **Evidence:** merge 15450f4; guard 0; unit tests 1897 passed (binary 23:55:13, after the merge); regress interp `-j 6` 85/86: `texpacks-screen` listed temporary packs another worker had put in the shared `game_assets/texture_packs` (via the worktree junction); rerun alone after they were removed, `--strict-state`: passed. Worker's PS1_MODEL_LOG in the Wine Cellar: one carry every 2 VBlanks, 16 groups, none doubled. Contact sheet `C:\tmp\room_visibility.png` (I looked: whole-room drawing covers the view with near walls and ceiling; grouped drawing shows the room laid out like the original, Ashley uncovered; the dump's textures were scrambled, fixed in merge 122).
- **Test hazard:** `texpacks-screen` depends on what is in the shared `game_assets/texture_packs`; workers must not leave packs there while a regress runs.

## Merge, 2026-12-09 (120): model replacement RAM scan made cheap
- **What:** new `modelscan` profile bucket. `findShp`/`findWep` used `std::search` over 2 MB (0.4-3 ms a try): now `findRecord`, an aligned-word scan (SSE2 behind `__SSE2__`, scalar elsewhere, so Android arm/MSVC use the word loop) visiting the same positions in the same order. `findRoom` (0.8-1.7 ms once a second while unbound) is now `findRoomSlice`, 256 KB per VBlank (first match in address order; a room binds up to 7 VBlanks later). Review nit applied in main: `roomZDrop()` restarts a partial scan (state load/reset/unbind).
- **Numbers** (3x, ms per VBlank avg/p95/max, before -> after): Wine Cellar field 0.100/0.27/1.07 -> 0.040/0.10/0.54; first fight 0.259/0.75/2.97 -> 0.070/0.28/0.36; zone change 0.012/0.01/3.21 -> 0.004/0.09/0.38; packs off 0 (nothing scans).
- **Review (Opus):** ship; equivalence, bounds, portability and slice state checked; one nit (applied).
- **Evidence:** merge c760064 + 098d566; guard 0; unit tests 1892 passed (binary 23:13:55, after both); regress interp `-j 4` 85/86, `credits-pages-16x9` (black holes in one widened backdrop shot; packs off, unrelated) passed rerun alone with `--strict-state`. No contact sheet (a measurement change).

## Merge, 2026-12-09 (119): CHD read-ahead (4-slot hunk cache + decode worker)
- **What (user asked to resume CHD work, 2026-12-09):** the guest alternates two streams about 2 hunks apart, which thrashed a one-hunk cache (1315 sync decodes vs 300 prefetch hits in New Game). `disc_image_chd.cpp` now keeps a 4-slot LRU of decoded hunks plus one worker that decodes the hunk after each newly loaded one (only when it follows one already held, so a seek prefetches nothing); the worker is the only `chd_read` caller while it runs (`chdMu_`). `PS1_CD_THREAD=0 PS1_CD_SLOTS=1` gives the old path. ECM untouched.
- **Numbers** (EU CHD, 1x, busiest 1 s window `cd` ms per VBlank avg/p95/max, worst VBlank; legacy -> default): New Game 1.95/3.20/4.18 (4.9) -> 0.07/0.55/1.10 (1.1); movie 2.01/3.39/3.70 (5.8) -> 0.08/0.78/1.38 (1.4); about 12% -> 0.5% of the frame. Other game copies were running: +-30%. Full table in docs/notes/performance.md.
- **Review:** the worker's reviewer pass found no runtime bug; its two test-file fixes (portable setenv, an empty-optional dereference) applied.
- **Evidence:** merge 8141f0b; guard 0; unit tests 1890 passed (binary 22:44:59, after the merge; the `DiscImageTest.Chd*` tests ran 100x in the worker, no failures); regress interp `-j 4` 86/86 (576 s; it runs the USA BIN, so CHD is covered by the unit tests and the four measured runs). No contact sheet (a measurement change).

## Merge, 2026-12-09 (118): SHP/WEP field checkpoint; default pack root
- **What:** the missing SHP match seen by the merge-117 worker did not reproduce (2x/3x/4x, 1x 16:9, state and card, four pack orders: SHP `df3a1781...` 255 vertices/24 bones and WEP `95860e76...` 3 bones match every time; the test pack had been regenerated at 21:25, likely the cause). Hardening: `game_assets/texture_packs` is a default pack root (the Settings screen sees `test-mannequin`); the SHP log line says when the packs have no models; unit test `ModelsSurviveMergingPacks`; regress `shp-wep-field` (Wine Cellar 3x, mannequin + room + checker, two Circles: asserts SHP and WEP matches, both ready, 20-24/24 bones posed; needs the local pack from `tools/make_test_model.py --mannequin`); `texpacks-screen` allows the optional mannequin pack.
- **Evidence:** merge 67ed9b4 (ROADMAP conflict resolved by hand); guard 0; unit tests 1885 passed (binary 22:13:48, after the merge); regress interp `-j 6` 85/86: `perf-field` (a wait-time check, two workers' game copies running) and the card fallbacks `map-field-no-trails`/`past-the-dragon` rerun alone with `--strict-state`: 3/3. Contact sheet `C:\tmp\model_shp_field.png` (I looked: at 3x the mannequin stands in Ashley's pose in the test room; 1x unchanged by design).

## Merge, 2026-12-09 (117): replaced characters and weapons depth-test against the replacement room
- **What:** the held branch c10eca2 (model replacement, held since 2026-12-08) finished: `rasterModel` tests replaced weapons/characters against the replacement room's 1/z buffer, gated on the room camera's H/OFX/OFY (rotation/translation can't be compared: each model carries its own). Buffers carry the room key; `roomZIsLive` needs the same VBlank and a matching bound room; `GPU::roomZDrop()` voids them on unbind/room gone, `loadState`, `reset()` and internal-res changes. Runtime SHP/WEP parsing reads vertices and keys only (UVs from glTF), so the merge-107/109 UV pairing fix doesn't apply.
- **Review (Opus):** first pass flagged a stale buffer used in the first frame after a load/unbind/room change (holes in Ashley and the new room) and the extra-VBlank liveness failing when a room polygon follows a VBlank split; fixed by the key check and drops, and the extra-VBlank liveness reverted. **Left (documented):** a display list split across a VBlank redraws the room and paints over characters drawn before that polygon; primitives before the room's first polygon; sprites without a depth test; full-buffer clear each frame.
- **Found:** in the Wine Cellar with `test-mannequin` + `test-room`, no SHP match is logged (Ashley stays original); a fix worker is on it.
- **Evidence:** merge 3ecc1c6 (a ROADMAP line-ending conflict resolved by hand); guard 0; unit tests 1884 passed (binary 21:39:03, after the merge); regress interp `-j 6` 85/85 (735 s, no card fallbacks). Contact sheet `C:\tmp\model_depth.png` (a unit-test scene, not in game: I looked: before, a weapon behind a room quad covers it; after, it is hidden and shows past the edge; the in-front case is unchanged).

## Merge, 2026-12-09 (116): texture-pack sources kept across save-state loads
- **What:** the texture-source map (which VRAM regions hold which upload hashes) is saved as an optional tail of the GPU state section; states without it load as before (`sectionLeft() > 0`). Chosen over rebuilding from VRAM because the key hashes the words as sent (differs from VRAM when mask bits were set) and VRAM doesn't show upload boundaries. After a load with packs active, restored sources are prefetched (no frames of original textures). `static_assert(sizeof(Source) == 24)`. `PS1_STATE_VERIFY` on a pre-tail state reports a harmless GPU-section mismatch (docs/notes/save-states.md). The pack-order checkpoints dropped `no_state`.
- **Review (Opus):** ship; nits applied (prefetch, static_assert, comment, verify note).
- **Evidence:** merge a451858; guard 0; unit tests 1883 passed (binary 21:22:54, after the merge); regress interp `-j 6` 85/85 (859 s, no card fallbacks). Contact sheet `C:\tmp\pack_after_load.png` (I looked: Wine Cellar with test-checker identical without a state and after a state load).

## Merge, 2026-12-09 (115): disc-read cost measured (profile `cd` bucket)
- **What:** a profile-only `cd` bucket (`prof::Cd`) times `VirtualFs::readSector` (the one sector-read choke point); `guest` excludes it. Performance step 4 split by format: **BIN/CUE measured, not needed** (busiest second 0.4% of the frame on warps/New Game, ~1.8% in a movie; worst single VBlanks 1.6-8 ms are cold-cache first touches). **CHD costs 21-24% of the frame in load and movie windows at 1x** (one decoded hunk kept, `chd_read` synchronous on the game thread; one movie VBlank 18.9 ms, over budget); a read-ahead worker inside the CHD image class is designed in docs/notes/performance.md, not built. ECM not measured (no ECM image here). CHD warp numbers invalid (only the EU disc is CHD; fixture addresses don't match).
- **Evidence:** merge d676d2f; guard 0; unit tests 1882 passed (binary 20:56:02, after the merge); regress interp `-j 6` 85/85 (488 s, no card fallbacks). No contact sheet (no output change).

## Merge, 2026-12-09 (114): texture packs enabled and ordered
- **What:** Settings > Video "Texture packs..." sub-screen (`texture_packs_menu.*`, built like Controls): every pack with a number and On/Off; Left/Right or Confirm toggles, L2/R2 move it up/down; higher packs win per whole texture (exact-key and any-CLUT files), lower packs fill gaps (`Controller::setPacks`, `indexPacks`, `mergeIndex`, `texture_pack_list.h`). Applies live. Persisted as `[display] texture_packs` / `texture_pack_order`; the old single `texture_pack` migrates to enabled-and-first. `PS1_TEXTURE_PACK` accepts `a|b`. Second test pack `assets/texture_packs/test-checker-b` (rotated hues, MANIFEST entries). Three unused texture-pack keys removed from the on-hold language files (deletion only).
- **Found:** a save-state load forgets the texture-source map, so replaced textures don't show until the room re-uploads; the order checkpoints use `no_state = true` for now. Fix dispatched.
- **Evidence:** merge 36afd7a; guard 0; check_strings 0 (343 ids); unit tests 1882 passed (binary 19:17:57, after the merge); regress interp `-j 4` 85/85 (1120 s, no card fallbacks) incl. new `pack-order-checker-first`/`-second` (red pixels ~39000 vs ~1600) and `texpacks-screen`. Contact sheet `C:\tmp\texture_pack_order.png` (I looked: both orders on the sub-screen; the Wine Cellar red with test-checker first, green with test-checker-b first).

## Merge, 2026-12-09 (113): MDEC on a worker measured, not needed (docs)
- **Measured** (PS1_PROFILE=1, PS1_MOVIE_STATS=1, Release, 1x, one game copy; a dedicated opening run since no fixture plays a movie; MOV/TITLE.STR over VBlanks ~850-3300): during the movie mdec is 0.28-0.32 ms avg / 1.5-1.7 p95 / 2.0-2.9 max per VBlank (~2% of 16.67 ms; guest 2.2-2.5 ms, 14-15%); whole opening at max speed 0.02 avg; 0 outside movies. The movie ran ~x64 real time at max speed. Performance step 3 marked "measured: not needed" (revisit if a handheld shows mdec >10% during movies). Docs only: docs/notes/performance.md, ROADMAP.md; no runtime change, so no regress. Run dirs `runs/20261209-182641-mdec-1x`, `runs/20261209-182835-mdec-max2`.

## Merge, 2026-12-09 (112): Controls rows named by what the button does (user request)
- **What:** the Controls screen's left column shows the in-game action, not the PS1 button name/icon: Move Up/Down/Left/Right, Action (Cross), Attack (Circle), Jump (Square), Menu (Triangle), Rotate Left/Right (L1/R1), Shortcuts (L2), Walk (R2), Zoom (Select), Free-Look (Start), First Person (R3), Unused (L3). Source: the game's Quick Manual (HELP01) plus a mips-analyst pass on the pad code (bit tests in BATTLE/BOOT); not checked by playing. Status lines use the names ("Jump cleared."). Labels don't follow the confirm layout (they name field/battle meanings; the layout only swaps menu confirm/cancel). New `[controls.action]` ids (English only).
- **Evidence:** merge cbac5b7; guard 0; check_strings 0 (334 ids); unit tests 1871 passed (binary 18:07:21, after the merge); regress interp `-j 4` 82/82 (474 s, no card fallbacks). Contact sheet `C:\tmp\controls_labels.png` (I looked: labels fit, no icons, columns fine). Offered to the user: hide the Unused (L3) row; give Start and R3 one label (the code treats Start|R3 the same: first-person look).

## Merge, 2026-12-09 (111): clearing a binding on the Controls screen
- **What:** Settings > Controller > Controls: Delete (keyboard) or Square (pad, only while the Controls screen is open; `MenuActions.ConfirmFollowsTheLayout` keeps Square inert elsewhere) clears the highlighted cell, writes "none" to controls.toml (round-trips), shows a dimmed "None"; the in-game prompt icon falls back to the game's own. Footer prompt "Del / Square: clear". Refusals: controller cells of D-pad, Cross, Circle, Start ("... must keep a controller button, or the menus can't be used.") and the fixed L2/R2 cells; keyboard cells can be cleared (host menus keep fixed arrows/Enter/Esc). Delete is reserved (can't be bound). Left: the real-pad check (the user's hardware).
- **Evidence:** merge 50ae605; guard 0; check_strings 0 (334 ids); unit tests 1870 passed (6 new; binary 17:31:33, after the merge); regress interp `-j 4` 82/82 (541 s, no card fallbacks) incl. new `controls-clear` (refused clear on Start, a keyboard clear, a pad clear). Contact sheet `C:\tmp\controls_unbind.png` (I looked: before, the refusal message, Square's pad cell showing None).
- **Follow-up (user, 2026-12-09):** replace the left column's PS1 button names/icons with one- or two-word descriptions of what each button does; dispatched.

## Merge, 2026-12-09 (110): precise (Clean) geometry tested in the wide buffer
- **What:** the three cases geometry-precision increment 2 left untested now have tests, and none showed a bug: precise vertices in the 16:9/21:9 wide buffer, frozen-packet reuse (fresh tags win, remembered fractions survive tag ageing), the merge-37 winding swap. 8 `GeometryWideN` unit tests (each at 428 and 560 wide); regress `pgxp` check (precise share from `[perf]`, cracks via tools/pgxp_holes.py) with checkpoints `pgxp-wide-cellar-16x9`/`-21x9` (Clean 3x, COMMAND menu held 300 VBlanks to freeze packets, then walk). Diagnostic-only runtime edits: `PS1_PGXP_PROBE` also paints the wide buffers' clear magenta; `PS1_PRESENT_TIMING_N` sets the `[perf]` interval (default 600).
- **Measured:** 100% of 3D polygons precise (242k at 16:9, 264k at 21:9), none mixed; ~20/24 crack samples a frame, the scene's own geometry (grate window, room edge; Original at 16:9 gives 23). Bars: min_precise 0.98, max_cracks 28/30. Left: the first-fight variant (its fixture starts mid-menu; the script never reached COMMAND).
- **Evidence:** merge f3e3b66; guard 0; unit tests 1864 passed (binary 16:58:01, after the merge); regress interp `-j 4` 81/81 (476 s, no card fallbacks). Contact sheet `C:\tmp\precise_wide.png` (I looked: Clean above Original, same Wine Cellar frame at 16:9 3x, margins drawn in both; magenta is the probe painting the void).

## Merge, 2026-12-09 (109): Ashley's still, triangle UV pairing (user confirmed fixed)
- **User report after 107:** textures looked scaled/rotated in places and the face was still wrong. **Root cause, from the game's own GP0 packets on the Status screen** (Opus investigation): in SHP/WEP face records a triangle's UV pairs sit one place ahead of its vertices (vertex k takes pair k+1 mod 3); we paired vertex k with pair k, scrambling every triangle. Of the 370 polygons drawn with Ashley's CLUT/texpage, 362 match 00.SHP faces; all 133 triangles that match a single face use UV order 1,2,0; quads were already right (file order). The texture (VRAM 0,384 128x128 8-bit) and CLUT matched exactly. The weapon's CLUT uses material palette 1, not 0 (`parseWep` takes a material index). The same pairing bug is fixed in tools/dump_models.py (its --verify passes: 418 weapons, 657 characters, 421 rooms). kStillsVersion 3 -> 4.
- **Evidence:** merge b85bd94; guard 0; unit tests 1856 passed (binary 16:33:25, after the merge); regress interp `-j 2` (a worker sharing the machine) 78/79: perf-fight missed its wait under load and modern-chest passed only from the card; both pass alone from the save state (2/2). Contact sheet `C:\tmp\ashley_still_fix2.png` (game Status screen beside old/new stills and a full-res render): face, chest piece, kilt, arms and legs match. **The user confirmed: "That looks correct now."** The still keeps its lighting (darker than the game's unlit Status screen); the user is happy with it.

## Merge, 2026-12-09 (108): Snowfly snow in the widescreen margins
- **Diagnosis:** the snow is GP0 0x62 translucent flat rects (1x1/2x2, three per flake) spawned only in x 0..319, so the 16:9 margins had none (nothing stretched; not GTE-projected, so no game patch).
- **Fix (`GPU::wideRect`):** in a snow frame, a flat translucent rect <= 2x2 outside the last window (`primSprite_`) and outside the HUD corner zones is drawn at its 4:3 place without the HUD shift, and one in the outer margin-width band at one edge is also drawn one picture width over into the opposite margin (wrap; same size and density). Gated per wide slot on the previous frame having >= 24 matching rects, so lone sparks are never copied. Switch `[widescreen] edge_wrap` in configs/vagrant_story.toml (default on); counter `[wide] edge-wrap n=` once a second.
- **Review (Opus):** first pass flagged the predicate matching any tiny translucent rect in any scene (mirrored sparks, minimap markers losing their shift) and a pixel check that couldn't catch it; fixed by the frame gate, `primSprite_`/HUD-zone exclusions, the counter, and new checkpoint `edge-wrap-off-21x9` (opening fight at 21:9, n=0).
- **Evidence:** merge 5ac8bdc; guard 0; unit tests 1856 passed (binary 15:44:49, after the merge); regress interp `-j 4` 79/79 (492 s). `snowfly-snow-16x9` passed only from the card once (backup pixel check: left margin 11.5 changed px a pair, bar 12, under load); passes alone from the save state 3/3, wrap counter n=148-216 a second; I lowered the backup bars to 6/16 (before the fix the left read 0) and reran 2/2. Contact sheet `C:\tmp\snowfly_margins.png` (I looked: flakes reach both margins only in the after column; they are faint). Open: flakes in the top HUD rows still take the HUD shift (small gap there); the 24-rect gate is an estimate.

## Merge, 2026-12-09 (107): Ashley's First Boot still
- **User report:** the Ashley preview didn't look like him in game (proportions, no face); maybe a prototype model. **Finding:** OBJ/00.SHP is the in-game Ashley (its texture key matches the game's runtime texture dump of him; docs/notes/texture-replacement.md). Our SHP parser read the texture from the wrong offset (trusted the section size; texels started ~260 bytes early: garbled face, green cast); it now reads texels after the palettes by count (u8 at +7, n*4 palette bytes), as tools/dump_textures.py does. Bones and SEQ pose decode correctly; the 'proportions' were full-body framing at 160x120 (head ~12 px): now framed waist-up (Camera.focus 0.76, yaw 0.55). Double-sided faces (flag bit 0) drawn both ways. Default Short Sword (OBJ/10.WEP) attached at bone 22 (placement from a check render, not confirmed against the game code). Stills cache version 2 -> 3, so caches regenerate.
- **Evidence:** merge ee9d3cf; guard 0; unit tests 1854 passed (binary 14:55:39, after the merge); regress interp `-j 6` 76/76 (584 s, no card fallbacks). Contact sheet `C:\tmp\ashley_still_fix.png` (I looked: the new still has a face, the right white/brown/black outfit and the sword; the Dragon is nearly unchanged; the in-game crop is tiny, so a full-res check render stands in). Open: his hair renders as thin upward strands; unconfirmed whether that matches the game (asked the user).

## Merge, 2026-12-09 (106): First Boot condensed to 4 pages
- **What (user decisions today):** [Game files] -> 1/4 Scaling (welcome line; Scaling picker Integer/Fill screen; Aspect ratio picker 4:3/16:9/16:10/21:9, Settings strings, preview of the shape) -> 2/4 Screen filter (Filter picker, Signal picker, Curvature + Phosphor glow when CRT; live preview) -> 3/4 Storage chest (footnote now "* Only items in the extra storage can't be exported to other versions of the game.") -> 4/4 Brightness (ends with Start the game, sets first_boot_done). Dropped: Display, Confirm/cancel, Volume, Controller check, Ready (defaults full screen, Modern confirm, volume 50%). Continue / Start the game pinned at the panel bottom under a divider (`Row::pinned` in menu.cpp). Phosphor glow default 0.3 -> 0.15, picker steps 0.05 with two decimals (First Boot and Settings). The aspect chosen in First Boot is applied before the guest runs (gpu.setWidescreen; touch controls and windowed size follow; PS1_ASPECT guard as at start-up); a mid-game rerun shows an "on restart" note.
- **Review (Opus):** no blockers; fixed: Android touch layout after the aspect change, the PS1_ASPECT guard, window shape, the mid-game note. Left: fr/it/de/es first_boot texts stale (languages on hold); the window-size page from the held branch has no home (branch `worktree-agent-ada40544d1e8c4d5b` stays unmerged); `HostMenu::pad`/`capturesButtons` unused.
- **Evidence:** merge 4c25500; guard 0; check_strings 0 (329 ids); unit tests 1854 passed (binary 14:46:49, after the merge); regress interp `-j 6` 76/76 (437 s, no card fallbacks) incl. new `first-boot-aspect-16x9` (log `[display] aspect ratio 16:9 (428 wide) from First Boot` once, battle sphere widened) and `first-boot-aspect-4x3`. Contact sheet `C:\tmp\first_boot_condensed.png` (I looked: every page, CRT rows, pinned actions, the two game frames).

## Merge, 2026-12-09 (105): widened backdrops without holes (D1)
- **What:** at 16:9 with 4:3 cutscenes off, cinematic backdrops (dawn sky, blue city, cathedral) showed black rectangles. Cause: the backdrop mosaic tiles are 2D to the wide pass (not GTE-tagged), so `GPU::hudShift` pushed the top-left/top-right tiles outward like HUD pieces, opening gaps (the VRAM strip was fully filled; the earlier texture-strip theory was wrong). Fix: `hudShift` returns 0 while the cinematic flag (`cutscene_`, merge 103) is on. In-engine dialogue with the HUD up has scene byte 0, so the HUD keeps its corner anchoring there. Not fixed: a 5 px black strip at the left edge (black at 4:3 too).
- **Review (Opus):** ship. Nits left: with 4:3 cutscenes Off the HUD snaps inward for its fade-out frames at a cinematic start (and possibly on fade-in within the 3-frame leave hysteresis); `check_holes` assumes the wide and display snapshots share a vertical scale (true for its only checkpoint).
- **Evidence:** merge cd7a8d8; guard 0; unit tests 1849 passed (binary 14:22:24, after the merge) incl. CinematicTopCornerPiecesStayCentred; regress interp `-j 6` 74/74 (501 s, no card fallbacks) incl. `credits-pages-16x9` with the new `holes` check (flagged the 3 sky shots before the fix, none after). Contact sheet `C:\tmp\widened_backdrops_fix.png` (I looked: rooftop sky, dawn sky and blue city whole at 16:9 after; the 'before' column shows the rectangles).

## Merge, 2026-12-09 (104): late input polling (Vulkan, default off) + SPU worker measurement
- **Late poll:** `[input] late_poll` / `PS1_LATE_POLL`, lead `PS1_LATE_POLL_LEAD_US` (1500). Only while display-paced (BFI / Classic Framerate), at speed 1x with the phase lock held, and on Vulkan (GL/GLES log `[input] late poll: unsupported on <renderer>`): the host loop sleeps until ~1.5 ms before the predicted guest VBlank, clamped to the next refresh minus 2 ms, then drains SDL events. Logic in runtime/input/late_poll.{h,cpp}. `PS1_LATENCY=1` adds `[latency] input` lines. Baseline table docs/notes/latency.md (120 Hz, provisional, busy machine): BFI full, expected press-to-pad-read 12.0 ms off -> 9.5 ms on, worst 20.4 -> 17.9; VBlank-to-photon unchanged 12.9 ms; Vulkan vs GL within 0.2 ms.
- **Review (Opus):** the sleep could overrun the next refresh (BFI flicker during load turbo / lock settling) and on GL shrank the render budget to ~6.5 ms; both fixed (lock + 1x gate, next-refresh clamp, Vulkan only); probe ordering fixed; slow-drain case documented. Default stays off; the reviewer judged default-on safe after these fixes. Not flipped yet: I'd want a quiet-machine 60 Hz measurement first.
- **SPU worker:** not built. Mixing already runs on the SDL audio callback thread; the game thread only queues timestamped writes. `spu` 0.18-0.23 ms/VBlank at 1x (1%), ~0.01 at max. docs/notes/performance.md; ROADMAP updated.
- **Evidence:** merges 177b077 + 3e6d7b4; guard 0, check_strings 0; unit tests 1848 passed (binary 13:24:43, after the merge); regress interp `-j 6` 74/74 (363 s, no card fallbacks). No contact sheet: input timing only, no picture change.

## Merge, 2026-12-09 (103): black margins on widened cinematic pages (D2)
- **What:** at 16:9 with 4:3 cutscenes off, black credits/text pages left stale scenery in the side margins. Cause: the pages are a 14x7 mosaic of 32 px textured quads (448 px wide) sampling a VRAM strip at (768,256) that the game only blackens under the 4:3 window; the wide pass widened the mosaic, so outer tiles showed old pixels. Fix: `GPU::blackPageMargins` in `buildWideFrame`: during a cinematic (`GPU::setCutscene`, set each BATTLE frame, cleared when BATTLE isn't resident) a frame whose 4:3 VRAM picture is >=85% black (mask 0x7FFF) gets its margin columns (outside the centre 320) blacked; the centre is never touched; row count from the display height; VRAM scanned before the slot copy. 4:3 paths untouched.
- **Review (Opus):** first version masked the centre with squeezed positions (could erode off-centre lit 3D in dark cinematic frames) and left the cutscene flag stale after BATTLE unloads; both fixed, plus hard-coded 224 rows and scan order. Accepted risk: a cinematic frame >=85% black with lit content in the margins loses that margin content.
- **Evidence:** merge 447106d; guard 0; unit tests 1835 passed (binary 13:12:35, after the merge) incl. BlackCinematicPageKeepsBlackMargins; regress interp `-j 6` 74/74 (406 s, no card fallbacks) incl. new `credits-pages-16x9` (`pages` check: >=10 black-page shots, <=20 lit margin px each). Contact sheet `C:\tmp\widened_pages_fix.png` (I looked: before, stale scenery in the margins; after, black margins, text intact; field, menu and battle at 16:9 still draw their sides). D1 (black rectangles in widened backdrops) is a separate fault in the same mosaic (tile grid starts at x=-49, wide picture at -54); still open.

## Merge, 2026-12-09 (102): frame-rate cap setting
- **What:** Settings > Motion "Frame-rate cap" (Display default, 60, 90, 120, 144, 240); `[display] frame_cap`, `PS1_FRAME_CAP`, test hook `PS1_FRAME_CAP_UNCLAMPED`. `FrameLimiter` (frame_pacing.{h,cpp}) throttles only the unpaced present path, shows the newest guest frame, re-syncs at 1+ period behind; clamped to a known display refresh; BFI/Classic Framerate stay display-paced and ignore it (the row says so); off under lockstep; guest timing untouched. Since the guest makes 60 pictures/s, a cap only bites while fast forwarding.
- **Review (Opus):** 'Display' identical to before. Fixed: frame-cap-120 floor failed on a quiet machine (now skip_first, floor_tolerance 0.12, cap-90 at FF 4x); early timer wake could double-present (loop until admitted); burst bound; lockstep. Left as is: up to ~12 ms input delay while FF is held and the cap bites (noted in ROADMAP). New opt-in `framerate = true` tag: the 5 frame-cap checkpoints and latency-paced are skipped by default and run with `regress.py --framerate` on a quiet machine.
- **Evidence:** merge 2cfa793; guard 0, check_strings 0; unit tests 1834 passed (binary 13:00:31, after the merge); full regress interp `-j 6` 73/73 (framerate ones skipped), 269 s, no card fallbacks. Then alone on a quiet machine (0 other game copies) `--framerate -j 1` 6/6: presents/s per 10 s window at FF 8x: cap 60 = 60.0/59.9/60.0/60.0/60.0; 90 = 90.0/89.9/89.3/89.7/89.7; 120 = 120.0/119.5/118.8/119.3/119.3; 144 = 143.4 then ~139; 240 = 192.6 then ~135 (144/240 host-bound at 8x; ceiling-only check). Contact sheet `C:\tmp\framerate_cap.png` (chart + log excerpt + text mock of the row; I looked at it).

## Merge, 2026-12-09 (101): regress save states kept per build
- **What:** `tools/regress.py` no longer deletes other builds' `<name>-*.state` fixtures (shared by every worktree through the `game_assets` junction, so parallel agents deleted each other's states mid-run: the cause of most 'failed under load' card fallbacks today). `prune_states()` removes only entries untouched for 12 h, then oldest-first beyond 2 GB, never anything touched in the last hour; reuse refreshes mtime. Documented in the regress.py docstring and docs/loop-runbook.md. `tools/test_regress_states.py` (prints ok). Two builds at once (worker's test): both kept their own `opening` state, 3/3 each, no card fallback.
- **Evidence:** merge on main; guard 0; tools-only (no C++). Full regress interp `-j 6` **74/74, zero card fallbacks, 310 s** (`C:/tmp/regress_m101.txt`; the previous two runs took 524-935 s with 2-7 fallbacks each). Disk: deleted runs/ older than 3 days (390 dirs): 79 -> 121 GB free.

## Merge, 2026-12-09 (100): load turbo over the black loading step
- **What:** in BATTLE transitions, the 8x load turbo now also covers step 3 (black "warp loading") after the last disc read, for at most 60 VBlanks (`kNoIoCap`). Steps 1, 2, 4 (the visible fades) stay at 1x: user decision 2026-12-09, fades are cinematic and must never be sped up. `PS1_LOAD_TURBO_IO_ONLY=1` restores the old rule. `PS1_LOAD_TRACE=1` logs `ev=` and each no-I/O extension. Found first: the host is not the load limit (51 ms wall for the whole New Game transition at max speed); the 1x cost was 48 frame-counted VBlanks of step 3 with no I/O.
- **Review (Opus):** the first version ran the fades at 8x (most of its zone-warp gain) and left step 3 unbounded over room-entry scripts; both fixed. An event-idle gate (0x800F4C34) was tried and dropped: it removes the whole New Game gain (the opening event script runs through that span), so the 60-VBlank cap is the only bound there. Extensions traced: New Game 2-48 VBlanks (cap never hit), past-the-dragon 4-5, past-the-wyvern none; no boss room traced. Sound-tick rate held 236-243/s.
- **Numbers at 1x:** New Game 936 -> 455 ms; zone warp 1003 -> 1017 ms (unchanged: the rest is fades); Continue 160 -> 175 ms (not a BATTLE transition). docs/notes/performance.md.
- **Evidence:** merge d18bb51; guard 0; unit tests 1827 passed (binary 12:26:52, after the merge); regress interp `-j 6` 72/74 with perf-field/perf-fight FAIL and 7 card fallbacks under load (fixture states deleted by parallel worktrees; fix on its way); all 9 passed alone `--strict-state -j 2` (`C:/tmp/rerun_m100.txt`). No contact sheet: the change is timing only (no picture change); MOVIE_STATS identical, title movie unaffected.

## Merge, 2026-12-09 (99): glow on OpenGL + afterglow swing trail
- **What:** the OpenGL presenter already ran glow + afterglow; checked against Vulkan on the same fight frame (glow component correlates 0.98-0.996; mean abs diff 0.53/255, at moving characters). `PS1_GLOW_BENCH` added to GL (`RendererOpenGL::capture`, wall clock around glFinish): 0.03-0.07 ms at 3840x2160 vs Vulkan 0.09-0.17 ms the same minute (other agents running). Swing trail: at default glow each frame carries a faint ghost of the blade's previous position, identical on both presenters; none at glow 0. Subtle at default strength. GLES not run (Android-only; same code with `PS1_GLES` header/format switches): device run left in ROADMAP.
- **Evidence:** contact sheet `C:\tmp\glow_gl_motion.png` (I looked: Vulkan/GL frames match; |default-0|x6 rows show the blade ghost on both). Merge f3a7054; guard 0, check_strings 0 problems; unit tests 1827 passed (binary 12:15:05, after the merge); regress interp `-j 6` 73/74, perf-fight FAIL under load + sound-at-8x/max card fallbacks; all 3 passed alone with `--strict-state`.
- **Found:** `game_assets/test_fixtures/states` is shared through the junction, so worktrees running other builds delete each other's save states mid-run: the cause of most 'failed under load' card fallbacks today. A worker is fixing it in tools/regress.py.

## Merge, 2026-12-09 (98): widened-cutscene survey (docs only)
- **What:** docs/notes/widescreen-cutscenes.md: four runs (16:9 with `PS1_CUTSCENES_43=0` vs 4:3) over the opening cinematic (65 wide frames) and the prologue from the `opening` fixture to the Wine Cellar (5659 wide frames, ~1570 in cutscenes). Runs in `C:\tmp\widened_cutscene_runs`. ROADMAP widescreen Open line corrected (the earlier "no broken edges" claim was too optimistic). No code changed; the 4:3 cutscenes warning stays as written.
- **Findings:** opening cinematic clean widened; prologue dialogue/field scenes fine (bubbles, letterbox, fades placed right; mosaic/tile transitions as at 4:3). **D1 (widened only, needs work):** axis-aligned black rectangles up to ~100 px and a black left strip in backdrops (dawn sky, blue city, cathedral, credits), for 100+ VBlanks while the VRAM picture is complete, so the wide pass is at fault. **D2 (widened only, probably small):** black credits/text pages are only 320 wide; the side margins show pieces of the previous 3D scene.
- **Evidence:** contact sheet `C:\tmp\widened_cutscenes.png` (eight 4:3 vs widened pairs; I looked at it: D1 holes and D2 stale side panels clearly visible). Merge 8c0a275, docs only (guard 0; no tests needed).

## Merge, 2026-12-09 (97): battle sphere unsqueezed at widescreen; dragon cutscene at 16:9 checked
- **Cause:** VS's battle sphere is short green GP0 0x42 line segments (R == B, G >= 3R); one end is a GTE output and the other is stepped off it, so `classify()` treated ~80% of the wide pass's line segments as 2D and drew them squeezed.
- **Fix:** new `GPU::lineNeighbour` (gpu.cpp): for that colour, when exactly one end matches a fresh squeezed GTE tag, the free end is unsqueezed relative to the matched end (`ox[miss] = ox[ok] + (x - xo) * den / num`); returns early at 4:3 (bit-identical). Wide-pass line counters log `[widescreen] lines vblank N: a 3D, b 2D, c battle-sphere` per 300 VBlanks in wide mode.
- **Review:** Opus reviewer on 4785ca2: ship after fixes. Should-fix: the first version used a global last-RTPS OFX (wrong when another projection pass ran before DrawOTag; ~54 px spikes). Fixed in fcbe155 by working from the matched end (global removed); test now checks where the free end lands, including a non-160 OFX case; counters reset per window; `map-field-button-16x9` (field, COMMAND menu, map) logs 0 battle-sphere matches.
- **Evidence (main):** merge b2ce704. check_strings 0 problems. Guard 0. Unit tests 1827 passed (binary 09:06:50 newer than the merge). Full regress interp `-j 4`: 74/74 in 402 s, no card fallbacks; new `battle-sphere-16x9` (2D line count tiny once the sphere is up, non-zero sphere count) and `battle-sphere-4x3` (no wide log). Mean green bounding box over the fight: 4:3 230x142 (w/h 1.62), 16:9 before 202x144 (1.40), after 230x144 (1.60). Contact sheet `C:\tmp\widescreen_sphere_dragon.png`.
- **Dragon at 16:9:** 4:3 cutscenes On pillarbox cleanly; Off, the widened dialogue/Sydney/dragon frames sampled show no broken edges or culling. The odd frames (#151201 blocky mosaic with a strip of the next scene, #140802 skewed floor) are the game's own transitions: the same at `PS1_ASPECT=4:3`.
- **Left:** other widened cutscenes; the colour rule is VS-specific in shared gpu.cpp (reviewer nit).

## Merge, 2026-12-09 (96): Fast Forward in the Controls list, R3 remappable, no fast forward in menus (user request)
- **What:** Controls gets a Fast Forward row (controller + key cells) after the 16 PS1 buttons, rebound by Confirm/press/swap and written to controls.toml as `fast_forward = ...` in `[keyboard]` and `[controller]` only when it differs from the default; Reset to defaults covers it. Fast forward is no longer reserved, so R3 can take the right-stick click (it swaps: FF takes R3's old button). The R3 hold-vs-tap split is kept only for a controls.toml that also gives the FF button a game binding; the screen keeps the two separate. A `FastForwardGate` (`runtime/input/ff_gate.h`) counts open `runHostMenu` menus (Settings and what it opens, First Boot, the debug menu): FF is dropped and its input logged as ignored; a scripted `ff` hold resumes after the last menu closes; an FF press during a rebind capture becomes the new input. `runHostMenu` clears the stale ">>" glyph on entry (`[settings] fast forward glyph hidden`) and restores it from the gated state on exit. Nintendo pads match FF through the A/B, X/Y swap. Logs `[input] fast forward on|off (key|pad X)`.
- **Evidence (main):** merge 14cff91. check_strings 344 ids, 0 problems. Guard 0. Unit tests 1826 passed (binary 07:41:27 newer than the merge). Full regress interp `-j 4`: 72/72 in 813 s; past-the-dragon passed only from the card, rerun alone `--strict-state`: 1/1. New `controls-ff`: scripted FF drops on Settings entry and resumes after; `[controls] r3: pad rightstick` with FF moving to leftstick; in Settings `fast forward ignored (key G)` / `(pad leftstick)`; in game `[pad] rightstick -> r3` and FF on/off for the left-stick click and G; glyph-hidden line expected. Contact sheet `C:\tmp\controls_ff.png`: FF row on the L3 click and Tab, then G; R3 on the right-stick click; no ">>" in either panel.
- **Left:** a real-pad check (presses are simulated SDL events).

## Merge, 2026-12-09 (95): "4:3 cutscenes" on/off setting
- **What:** Settings > Video row "4:3 cutscenes" after Aspect ratio, On by default, greyed at 4:3, applies live; help text warns that widened scenes may show unfinished edges, missing actors or an empty backdrop (option kept visible, per the user). Movies stay 4:3. `[display] cutscenes_4_3`, `PS1_CUTSCENES_43=0/1`. Detection keeps running when Off, so turning it On mid-cutscene cuts to 4:3 at once. New ids in all five lang files with English text (translations on hold).
- **Evidence (main):** merge 7934475. check_strings 343 ids, 0 problems. Guard 0. Unit tests 1812 passed (binary 07:27:49 newer than the merge). Full regress interp `-j 4`: 71/71 in 406 s, no card fallbacks; new `cutscene-16x9-off` (picture stays 428 wide through the cinematic), `cutscene-16x9` still passes. Contact sheet `C:\tmp\cutscene_toggle.png`: three opening-cinematic frames On (4:3 pillarboxed) vs Off (widened, separate runs), room geometry continues to both sides, no culled actors; the early camera sweep's black spikes appear in 4:3 too, with extra black wedges at the left edge when widened.
- **Left:** other cutscenes widened, the battle sphere squeeze, the dragon cutscene at 16:9.

## Merge, 2026-12-09 (94): filter preview uses the pre-menu frame
- **What (user decision: hide the menu, keep the HUD):** the COMMAND-list entry hook in `vs_menubar.cpp` (`func_800C930C`) now also handles mode 2 (opening from field/battle; mode 1 = returning from a submenu, not captured) and calls a new open handler; `capturePreMenuFrame()` in main_host.cpp keeps one `composeDisplaySnapshot` copy per opening (no per-VBlank work). A Settings pause from the menu bar uses that copy as the preview background (uniform shrink, never stretched); from the title or with no copy it falls back to the current frame. Logs `[menubar] COMMAND menu opening: kept the pre-menu frame (vblank N)`, `[filterpreview] background: pre-menu frame vblank N`, `[filterpreview] menu strip differs from the paused frame: N px`.
- **Evidence (main):** merge b6427ef. check_strings 0 problems. Guard 0. Unit tests 1810 passed (binary 07:08:40 newer than the merge). Full regress interp `-j 4` under heavy load (two workers' regress running): 68/70 in 912 s; perf-field and perf-fight timed out (338/457 s runs) and five passed only from the card; all 7 rerun alone `--strict-state`: 7/7. `filter-preview` expects the three lines and forbids `background: current frame`. Contact sheet `C:\tmp\filter_preview_premenu.png`: Sharp pixels and CRT over the Wine Cellar, HUD present, no COMMAND menu.
- **Note:** pushed before this regress finished (a ROADMAP push carried the merge); the regress then passed as above.

## Merge, 2026-12-09 (93): recompiler leftovers (comments, StateNeedsInterp)
- **What:** removed `OsdBanner::StateNeedsInterp` (osd.h/.cpp) and its `osd.state_needs_interp` string in all 5 `assets/lang/*.toml`; reworded stale recompiler comments in bios.cpp, event_system.cpp, emu_compat.cpp, interpreter.cpp, main_host.cpp, psyq_libgpu.cpp, ps1_runtime_macros.h and cpu_context.h; `configs/*.txt` headers and `.claude/agents/*.md` say port/interpreter. Remaining `recomp` matches are real identifiers (`recomp_context`, `ps1recomp::`), the metadata filename, deliberate "old" references and the RecompOne credit. ROADMAP leftover line now lists only `binary_path` release-build residency.
- **Evidence (main):** merge 9e3e2a3. gen_metadata regenerated: only line endings differ (restored). check_strings 341 ids, 0 problems. Guard 0. Unit tests 1810 passed (binary 06:41:41 newer than the merge). Full regress interp `-j 4`: 70/70 in 404 s.

## Merge, 2026-12-09 (92): analog axes and a mid-game start state in bug-report replay
- **What:** `inputs.txt` / `PS1_INPUT_SCRIPT` take `<vblank>:axes=<lxlyrxry>` (four hex bytes, 80 = centred), written only on change and replayed with `setAnalog` (the host maps real sticks to the d-pad, so today axes move only through scripts). Two rolling raw states, one every 9000 VBlanks (~3.6 MB each, cleared on a state load); a report writes the oldest one its 5-minute input ring still reaches as `start.state` (~1.3 MB deflated, dropped above 24 MB) and `inputs.txt` starts right after it. Replay: `PS1_REPLAY_CLOCK=1 PS1_STATE_LOAD=<report>/start.state PS1_INPUT_SCRIPT=@<report>/inputs.txt` (same build). No usable state: replay from boot as before. docs/notes/bug-reports.md updated.
- **Evidence (main):** merge 7512c72. check_strings 0 problems. Guard 0. Unit tests 1810 passed (binary 06:19:43 newer than the merge). Full regress interp `-j 4`: 70/70 in 422 s; new `report-source` (walk in the Wine Cellar with axes moving, take a report) and `report-replay` (load its start.state, play inputs.txt): VBlank 4214 original x,y,z = [190, 0, 310], replay = [190, 0, 310], difference 0. No contact sheet (numeric check). No reviewer pass: the rolling capture reuses the save-state capture at the interpreter safe point (< 1 ms every 2.5 min).
- **Left:** the user's playtest (keeps the ROADMAP item open).

## Merge, 2026-12-09 (91): in-game Filter/Signal live preview
- **What:** Confirm on Settings > Video "Screen filter" or "Video signal" (prompt bar shows "Preview") opens a panel over the paused game's last picture: Filter and Signal rows, Curvature above them while the filter is CRT; Up/Down row, Left/Right option, applied live; Confirm keeps, Cancel restores; both return to Settings. Pad and keyboard. New ui/filter_preview.{h,cpp}, `drawRowsPanel` in menu.cpp, `runFilterPreview` in main_host.cpp, a `draw` hook on HostMenu. A widescreen picture is shrunk uniformly onto the 4:3 canvas (letterboxed, never stretched).
- **Evidence (main):** merge 0e944be. check_strings 342 ids, 0 problems. Guard 0. Unit tests 1806 passed (binary 05:49:29 newer than the merge; 8 new FilterPreview.*). Full regress interp `-j 4`: 68/68 in 384 s, no card fallbacks; new checkpoint `filter-preview` (CRT curvature 0.2 + Composite kept; LCD + S-Video cancelled, old values back). Contact sheet `C:\tmp\filter_preview.png`: panel over the Wine Cellar with Sharp pixels, Scanlines, CRT + Curvature row, CRT + Composite, then Settings showing CRT TV / Composite.
- **Left:** the HUD is not hidden (the paused picture still has the HUD and COMMAND menu); needs a GPU-side 2D mask or a guest hook. Noted in ROADMAP.

## Check, 2026-12-09: glow cost at 4K; notify-cost branch not merged
- **Glow at 4K (merge 45 leftover):** quiet machine (no other game copies), Vulkan, `PS1_SHOT_FILTERS=crt PS1_SHOT_FILTER_SIZE=3840x2160 PS1_GLOW_BENCH=200 PS1_CRT_GLOW=0.3`: crt 0.682 ms, crt + glow 0.740 ms, **glow adds 0.059 ms** (target < 0.5 ms). Run `runs/20261209-050010-glowbench` (title screen; the cost is per output pixel, so the scene doesn't matter). ROADMAP glow item updated; left: the weapon trail in motion, GL/GLES smoke.
- **Shadow-queue notify (worker be4dabe, not merged):** counting waiters to skip `notify_all` cut game-thread `gpu` only ~0.1 ms at 4x K=4 (1.85 → 1.74 Wine Cellar; 0.58 → 0.57 fight), inside noise; `gpu` grows with K (1.33/1.40/1.74 at K=1/2/4) from cache/memory contention, not locks. Not worth extra wakeup bookkeeping in reviewed threading code: only its gpu.h comment fixes and the measurement (docs/notes/performance.md) were taken (b05937f).

## Merge, 2026-12-09 (90): K banded shadow workers (performance increment 3)
- **What:** the N× shadow pass runs on K workers, K = min(hardware threads - 2, 4) (>= 1), `PS1_SHADOW_THREADS=K` override (1 = merge 89, 0 = inline). Every worker sees every job in order but draws only 1x rows with y % K == id; each keeps its own VRAM copy `wvs_[id]` replaying the whole plot log (tags only for its rows), so no barriers; a job pops when all workers finish it, `done` = min; the snapshot reads `wvs_[0]`. `tools/gpu_replay --shadow-thread K`.
- **Result (worker, 4x, one copy, K=1 → K=4):** Wine Cellar max speed x2.2 → x7.0 (wall 7.55 → 2.39 ms); fight max x4.1 → x11.4 (4.05 → 1.46 ms); Wine Cellar normal speed `swait` 2.1 → 0.27 ms. Game-thread `gpu` up 0.5-0.7 ms with K=4 (queue notify contention, unmeasured). The `shadow` column is now CPU time summed over workers, not wall time: don't compare with merge 89 figures.
- **Review:** Opus reviewer on 27ebcf8: ship, no blockers. Row ownership consistent (incl. K=3, wrapping rows), materialise blocks owned, texture/CLUT/filter taps read the private copy, queue index math and reference stability fine, `done` as min publishes all writes, snapshot of copy 0 sound. Nits (not fixed): gpu.h comments still say `wv_`/"the worker"; `setShadowThreads` while running applies at the next start.
- **Evidence (main):** merge fafaff0. check_strings 0 problems. Guard 0. Unit tests 1798 passed (binary 04:29:40 > merge 04:29:20; `GpuShadowThread.*` compare inline vs K=1,2,4). Full regress interp `-j 4`: 67/67 in 386 s. Main 4x: `perf-fight-max` x10.6 real time (`runs/20261209-043706-regress-perf-fight-max`), `perf-field` real time with swait 0.24 ms. Worker replay hashes identical for K=0,1,2,4 (Cellar 2x/4x, fight 4x). Worker 4x fight screenshot (`runs/20261209-042547-regress-perf-fight/shots/hires_00360.png` in its worktree): command menu, HUD and Ashley clean, no band seams.
- **Left:** handheld (4-8 thread) numbers; spell-effect fight and movie measurement; notify one worker at a time to cut game-thread `gpu`; the comment nits.


## Merge, 2026-12-09 (89): N× shadow pass on a worker thread (performance increment 2)
- **What:** at 2x-4x the hi-res shadow rasteriser runs on one worker thread (`PS1_SHADOW_THREAD=1` default, `=0` inline). The game thread queues per-polygon jobs with a copy of the draw state (`RasterEnv`); every 1x VRAM write (`plot()`, `forgetHiRes()`) is logged in order and replayed into a worker-side VRAM copy, so texture/CLUT fetches see VRAM as at submission; logs flush at the end of every GP0 command, upload and `writeVramWords`. The VBlank snapshot waits only for jobs whose rectangle can touch the display; full joins at internal-res switch, reset/loadVram, load state, true-colour switch, shutdown; texture replacement, model/room packs and the PGXP probe fill join and run inline. Queue cap 16 MB. Profile gains `swait` (game thread blocked on the worker). `tools/gpu_replay` gains `--shadow-thread 0|1`, `--snapshot-hash`.
- **Result:** game-thread `gpu` at 4x: Wine Cellar 10.4 → 1.4 ms, fight 8.7 → 1.2 ms per VBlank; freed time becomes idle. Max-speed throughput barely moves (x2.1 → x2.3 field, x3.8 → x4.1 fight): the snapshot waits for the frame just drawn, so the single worker is now the bottleneck. Next: band-split large triangles over more workers.
- **Review:** worker's reviewer found a blocker (plot logs after the last polygon invisible to a cross-thread snapshot), fixed with per-command flushes and a test. Independent Opus re-review of 4d4f307: ship, no findings. Perf notes only: with a model pack on, every polygon joins (no gain, small overhead); a full-VRAM fill logs ~4 MB of plot records.
- **Evidence (main):** merge b0007f9. check_strings 0 problems. Guard 0. Unit tests 1798 passed (binary 03:16:04 > merge 03:15:41; `GpuShadowThread.*` render one random GP0 stream inline vs threaded at 2x/3x/4x, filter on/off, live switches, VRAM loads, cross-thread snapshot; a mutant skipping the snapshot wait fails). Full regress interp `-j 4`: 67/67 in 384 s, no card fallbacks (regress runs at 1x). Worker replays: every hires/snap hash and final VRAM hash match inline vs worker on the Wine Cellar (21911 VBlanks, 2x+4x) and fight (31122 VBlanks, 4x) recordings. Main `perf-field` at 4x (`runs/20261209-032326-regress-perf-field`): passed, real time, gpu 1.33 ms, shadow (worker) 10.9 ms, swait 2.2 ms avg. Worker 4x screenshot `runs/20261209-030834-regress-perf-field/shots/hires_01400.png` (in its worktree): Wine Cellar field, HUD and models correct.
- **Left:** band-split over several workers; handheld numbers; model-pack path is inline.


## Merge, 2026-12-09 (88): optional bilinear texture filtering (hardware renderer increment 5)
- **What:** Settings > Video "Texture filtering" Off (nearest, default) / Bilinear, after Geometry; `[display] texture_filtering`, `PS1_TEXTURE_FILTER`, live via `GPU::setTextureFilter`. Only at internal res 2x-4x, only GTE-produced textured polygons in the N× shadow pass (`shadowTriangle`); sprites, rects, 2D quads and menus stay sharp. Method: four taps on texel centres, each through the CLUT then the texture window; colour averages opaque taps only; the nearest texel alone (clamped to the inclusive UV box, as Off samples) decides hole and STP, so the silhouette matches Off; neighbour taps clamped to the polygon's texel box or wrapped through the texture window. Row greyed (with a help line) at 1x or with Geometry = Original. No xBR.
- **Review:** Opus reviewer on c8c3847: indexing, weight divide, gate, Off bit-identical, threading all fine; should-fix: the far-edge clamp moved the nearest texel (silhouette shift on inclusive UVs). Fixed in 69d86a8 with `TextureFilterTest.FarEdgeTexelKeepsTheSilhouette`; also a mangled doc path and the greyed row.
- **Evidence (main):** merge dd17215. check_strings 336 ids, 0 problems. Guard 0. Unit tests 1791 passed (binary 02:03:21 > merge 02:02:56). Full regress interp `-j 4`: 67/67 in 379 s, no card fallbacks. Worker contact sheet `C:\tmp\texture_filtering.png` (from c8c3847, before the edge fix): 4x Wine Cellar, Ashley and floor smoother with Bilinear, no dark fringes, menu text identical. Main smoke `runs/20261209-021021-texfilter-main` (4x + bilinear) only reached the title (my script didn't load the card): 2D unchanged.
- **Left:** cost not measured (four fetches per filtered sample; use PS1_PROFILE); a contact sheet after the edge fix.


## Merge, 2026-12-09 (87): PS1_PROFILE frame-time profiler and performance baseline
- **What:** `PS1_PROFILE=1` logs one `[profile]` line every `PS1_PROFILE_SECS` (default 5): avg/p95/max ms per VBlank and % of the 16.67 ms budget for wall, guest (derived), gpu, shadow, mdec, snapshot, idle, spu, present. Off: one inline-bool test per hook, no clock reads. `include/runtime/profile.h`, `src/profile.cpp`; hooks in gpu.cpp (around `executeGP0Command`, `onVBlank`), mdec.cpp, spu.cpp, main_host.cpp; the shadow stage reads the existing `hrNanos_` counter. Four `perf-*` checkpoints (field/fight, normal/max speed) check only that the line appears (no timing thresholds).
- **Baseline (docs/notes/performance.md, runs 20261209-013916..014235, one copy at a time, one idle copy from another session present):** at 1x the game thread needs about 1.3 ms per VBlank (interpreter 0.2-0.4 ms); headroom at max speed x19 field, x24 fight. At 4x the N× shadow pass is 6.7-9.5 ms per VBlank, about 90% of game-thread time; headroom x2.1 field, x3.8 fight. Hotspots: (1) the 4x shadow pass, (2) the 1x rasteriser (~1 ms). Next increment: move the shadow pass to a worker thread (it writes only the display buffer; join at VBlank; check hashes against inline).
- **Evidence (main):** guard 0. Unit tests 1782 passed (binary 01:49:49 newer than the merge). Full regress interp `-j 4`: 67/67 in 387 s, no card fallbacks.
- **Left:** handheld numbers; a fight with spell effects (the fixture is an idle first-fight view, so a floor); a movie for `mdec`.


## Merge, 2026-12-09 (86): in-game Controls screen (button rebinding)
- **What:** Settings > Controller > "Controls..." lists every PS1 button (d-pad x4, Cross, Circle, Square, Triangle, L1, R1, L2, R2, L3, R3, Start, Select) with its controller button and key as prompt icons (family on show, Xbox when unknown). Left/Right picks the column, Confirm waits for the press (Esc cancels a key wait; a pad-only player times out after 5 s); an input already in use swaps with its owner; L2/R2 on the pad are fixed (triggers). Refused with a reason: Esc, F1-F12, Alt/OS keys, fast-forward/map/bug-report/debug keys, the Guide, map and fast-forward buttons. "Reset to defaults" asks twice. Applies at once and writes controls.toml, keeping comments and other keys (writes only lines that differ from the built-in layout plus game defaults; a rewritten binding line loses its own trailing comment). Usable with a pad alone or a keyboard alone. `tools/smoke.py` now gives each run a scratch `PS1_CONTROLS`; pad presses log `[pad] <button> -> <ps1>`; menu scripts take `key:`/`pad:` steps and `PS1_INPUT_SCRIPT` takes `key=`/`pad=`.
- **Note:** R3 shows the left-stick click and L3 shows None on purpose: configs/vagrant_story.toml maps `leftstick = "r3"`, `rightstick = "none"` (VS's first-person view is R3; the right-stick click is fast forward).
- **Evidence (main):** merge 24c6d6d. check_strings 0 problems. Guard 0. Unit tests 1779 passed (binary 01:22:02 > merge 01:21:36; new test_controls_menu.cpp). Full regress interp `-j 4`: 63/63 in 451 s; card fallbacks classic-chest, cutscene-16x9, map-hold-triangle, map-tap-menu rerun alone `--strict-state`: 4/4. New checkpoint `controls-rebind`: Start key Return→P, Start pad Start→X (swaps with Square); a pad X at the title logs `[pad] x -> start` and NEW GAME begins. Contact sheet `C:\tmp\rebind_ui.png`.
- **Left:** no way to unbind a button; chords and fast forward not in the UI; real-pad check (all presses simulated as SDL events).


## Merge, 2026-12-09 (85): live internal-resolution switching (hardware renderer increment 3)
- **What:** Settings > Video "Internal resolution" applies without a restart. `GPU::requestInternalRes(n)` from any thread; the game thread applies it at its next GP0 word (`applyInternalRes`). `setInternalRes` nearest-resamples blocks with a current tag (others show their VRAM word; VRAM untouched; 1x frees the shadow), resamples the widescreen slots instead of clearing them, and clears `roomZ_`. The VBlank snapshot is fenced out by an atomic busy counter (refused snapshots release it at once); a new `snapMutex_` serialises snapshots (they raced on `hrSpare_` before this change too); `loadState` applies a pending switch before its own snapshot; in widescreen the snapshot is skipped during a switch so the last wide frame stays (never the squeezed 4:3 fallback). The Vulkan presenter always allocates its max-size source image. Help text updated in en and the existing fr/it/de/es entries (removing "on restart"; maintenance of existing text, not new translation work). `PS1_SETTINGS_SCRIPT` takes `;`-separated parts, one per opening.
- **Review:** Opus reviewer on 3be2215 found a use-after-free (bool busy flag with overlapping snapshots via `loadState`) and a never-stretch break in widescreen (wide slots cleared on a switch); both fixed in cd231f3, re-reviewed: ship (lock order snapMutex_ → displayMutex_ only; no waiter starvation; skipped snapshot keeps the previous frame).
- **Evidence (main):** merge 1a01c80 (configs/regress.toml conflict: kept latency-paced and both new checkpoints). check_strings 0 problems. Guard 0. Unit tests 1751 passed (binary 01:12:24 > merge 01:12:18; new `LiveSwitchKeepsDrawnBlocksAndVram`, `LiveSwitchThenDraw`, `SwitchWhileSnapshotsOverlap`, `GpuWidescreenTest.LiveSwitchKeepsTheWidePicture`). Full regress interp `-j 4`: 62/62 in 369 s, no card fallbacks (new `internal-res-live`, `internal-res-live-16x9`). Contact sheet `C:\tmp\live_internal_res.png`: 1x blocky → 4x/2x smooth, no corruption; 16:9 after 2x→4x stays wide once the menu closes.
- **Left:** GL/GLES not smoked; the `loadState` path only covered by the unit test; increments 4 (GPU replay) and 5 (texture filtering).


## Merge, 2026-12-09 (84): Rumble strength row
- **What:** Settings > Controller "Rumble strength" (Off / 25 / 50 / 75 / 100 %, default 100), applied live, `[controller] rumble_strength` in settings.toml, logs `[rumble] strength N%`. No second on/off row: the existing "Vibration" row is the game's own flag (vs_main_settings+0x0B), and the game stops sending motor bytes when it's off. Test `RumbleStrengthStepsAndShowsOff`; existing `Rumble.*` tests cover `decodeRumble` scaling.
- **Evidence (main):** merge d4b8666. check_strings 279 ids, 0 problems. Guard 0. Unit tests 1747 passed (binary 00:46:12 > merge 00:46:04). Full regress interp `-j 4`: 60/60 in 326 s, no card fallbacks. Contact sheet `C:\tmp\rumble_rows.png` (100/75/50 %). Worker: `rumble-fight` with `PS1_RUMBLE_STRENGTH=50` logs `small=40 large=40 -> low=8224 high=0` (0x40 x 257, halved).
- **Left:** trap check (no fixture triggers a trap); Android vibrator; a real pad (nothing felt on hardware).


## Merge, 2026-12-09 (83): latency-paced regress checkpoint
- **What:** new checkpoint `latency-paced` (configs/regress.toml): field from the `opening` save, 40 s, `PS1_LATENCY=1`, `PS1_BFI=full` (the presenter only paces with BFI or Classic Framerate on), `serial = true` so it runs alone after the parallel batch. New `latency = {min_lines, p50_max, p95_max, max_max}` key checked by `check_latency()` in tools/regress.py: at least 2 `[latency] paced:` reports; fails if p50 > 16 ms, p95 > 22 ms or max > 60 ms (a synthetic p50 of 21 ms is rejected). The probe has no queued-frame counter, so the check uses latency: a second queued frame adds a whole refresh (8.3 ms at 120 Hz, 16.7 ms at 60 Hz).
- **Measured (worker, 120 Hz display, 3 runs alone):** p50 9.05-9.68 ms, p95 10.3-11.1 ms, max 10.9-13.8 ms (one spike 28.95 ms); 0 missed refreshes, 599/600 pictures held one period.
- **Evidence (main):** merge cd5376f. Guard 0. Full regress interp `-j 4`: 60/60 in 337 s (latency-paced PASS, run alone at the end), no card fallbacks. Only Python/TOML changed, so no unit-test rebuild.
- **Left:** on a 60 Hz display the 16 ms p50 bound is only about 3 ms above the earlier 12.8 ms figure: measure there and loosen if it flakes. Late-input-poll option and the Vulkan vs GL baseline table still open.


## Merge, 2026-12-09 (82): First Boot controller-check page
- **What:** new page 9 of 10 (before Done): names the detected pad and its icon family (unknown pad shows Xbox, per user decision; "No controller detected" otherwise) and a diagram of every PS1 button that lights up while pressed (pad, triggers, keyboard). Pad buttons only light here; Start continues; Enter/Esc work on the keyboard. New host hook for pad state and script verb `hold:cross+l1` for captures. The Display and Scaling pages already existed (same `video.display.*`/`video.scaling.*` ids and values as Settings > Video); a test pins them. English strings only.
- **Evidence (main):** merge 42d9f61. check_strings 277 ids, 0 problems. Guard 0. Unit tests 1746 passed (binary 00:10:32 > merge 00:10:07). Full regress interp `-j 4` (two workers also running): 59/59 in 739 s; card fallbacks map-field-no-trails, room-pack-on rerun alone `--strict-state`: 2/2. Contact sheet `C:\tmp\first_boot_pages.png` (Display, Scaling, Controller idle, Controller with d-pad Up/LB/Start/A held, gold highlight, Xbox icons).
- **Left:** R3/RS cell doesn't draw (no binding); physical-pad check; widescreen page (needs widescreen) and window-size page; real disc art.


## Merge, 2026-12-09 (81): ROADMAP audited against the code
- **Why:** three workers in a row (merges 74, 79, 80) were sent to build "open" sub-items that already existed.
- **What (ROADMAP.md only, no runs):** ticked Debug tools, Tests-from-save-state, Title screen 2D in widescreen, Cached interpreter, Settings menu on the title (literal done-when met; rows for renderer, window size and key rebinding still missing, noted in the item). Corrected stale "Left/Next" lines: hardware renderer (increments 1, 2, 6-9 done; 3-5 open), force feedback (rumble exists since merge 53; Settings rows open), Android (milestone-1 list done; user check on arm64 handheld), First Boot (DISC/ install step done), texture replacement (texture half done; model half on hold). Items whose only remaining step is a user check on real hardware are marked "left: user check on ...". Untouched: everything ON HOLD; 60 fps, HUD/UI.
- **Unsure (worker):** whether First Boot's Buttons page covers the controller-check page (the First Boot worker is on it now); no 4:3-cutscene on/off setting was found.


## Merge, 2026-12-08 (80): load confirmation extracted and tested
- **What:** both asked-for save-state fixes already existed: `StateChordGate` (runtime/input/state_chord.h) hides Select+L1/R1/Right from the game until all are up (Select held 150 ms and pulsed back if only tapped; 6 tests), and a hotkey load needs a second press of the same slot within 2 s ("PRESS AGAIN TO LOAD SLOT n" with the thumbnail; scripts and `PS1_STATE_*` hooks skip it). The confirmation logic moved out of main_host.cpp into `runtime/input/load_confirm.h` (`LoadConfirm`) with 3 tests (arm/confirm, 2 s expiry, slot change re-arms). ROADMAP: only "FMV frame after load" left.
- **Evidence (main):** merge 24b6098. Unit tests 1742 passed (binary 23:54:55 > merge 23:54:41). Guard 0. Full regress interp `-j 4`: 59/59 in 302 s, no card fallbacks (the worker's run had 6 under load). No contact sheet: the input script can't send F7 or the pad chord (only `state_save`/`state_load`, which skip the confirmation); `state-field` covers save then load.
- **Left:** FMV frame after load; a script hook for the hotkey path if a regress checkpoint is wanted.


## Merge, 2026-12-08 (79): Settings Display/Scaling rows verified
- **What:** Video > Display (Full screen / Window) and Scaling (Integer / Fill screen = fit 4:3 sharp-bilinear) already existed, apply live and persist to `[display] mode/scaling`; reachable with L1/R1 + d-pad. Adds test `SettingsMenu.DisplayModeRowSwitchesFullscreenAndWindow`; ROADMAP sub-bullet updated (item stays open for a real 1080p panel and a handheld). No stretch mode exists or was added.
- **Evidence (main):** merge 6910af3. Unit tests 1739 passed (binary 23:53:38 > merge 23:53:23). Guard 0. No full regress (test and ROADMAP only); worker's regress interp `-j 4`: 59/59. Contact sheet `C:\tmp\display_modes.png` (Window/Integer, Fill screen, Full screen, back to Window); scripted run's settings.toml ended `mode = "windowed"`, `scaling = "fit"`.
- **Left:** check on a real 1080p/1440p panel and a handheld; not driven with a real pad.


## Merge, 2026-12-08 (78): recompiler archive step 7, docs and comments; the archive is done
- **What:** README, building.md, interpreter.md, overlays.md, text-packs.md, room-sweep.md, international.md describe the interpreter-only port and point to tag `archive/recompiler-2026-12-08`; stale comments fixed in gte.h, psyq_hle.h, psyq_registry.h, config.cpp, dma.cpp, gool files, regress.py, regress.toml; `ps1recomp/.github/workflows/ci.yml` drops `-DPS1RECOMP_USE_STUB=ON`; `docs/port-maps/vagrantstory_recomp.md` kept (it maps the external repos, still cited by references.md). ROADMAP "Mothball the recompiled build" ticked.
- **Merge note:** the worker's branch started before merge 77 (worktree created from origin/main before the push), so it reported step 6 as not done. Its comment edits in the seven runtime files step 6 rewrote conflicted; main's versions kept. Its ROADMAP "Step 6 left" line corrected. Also on main: configs/*.txt headers name gen_metadata.py instead of regen.py.
- **Evidence (main):** merge b64092e. Regenerated metadata identical (line endings only). Guard 0; check_strings 0 problems; `build/game` builds; unit tests 1738 passed (binary 23:45:32 > merge 23:44:31). No regress: docs and comments only, plus one usage line in regress.py.
- **Left over (small):** `OsdBanner::StateNeedsInterp` and a few stale comments in those seven runtime files; docs/notes/international.md and interpreter.md still have historical regen.py/PS1_DIFF passages; `.claude/agents/*.md` checked by step 3. `binary_path` residency for release builds still open.
- **Lesson:** dispatch only after pushing, or a worktree may branch from the pushed tip and miss the local merge.


## Merge, 2026-12-08 (77): recompiler archive step 6, the interpreter is the only CPU in the runtime
- **What:** removed `Backend`/`Recomp` selection (`backend()`, `setBackend()`, `parseBackend()`, `backendName()`; `PS1_CPU` and `[runtime] cpu` no longer read), `recomp_dispatch`/`recomp_lookup`/`recomp_overlay_lookup`/`recomp_init_dispatch_table` and their externs, `recompiled_out_stub.cpp` and the `RECOMP_SRC`/`PS1RECOMP_NO_GAME_CODE`/`PS1RECOMP_USE_STUB` CMake bits, the `PS1_DIFF` differential test and its sandbox in interpreter.cpp (`diffTest`, `SandboxAbort`, in-place `callGuest`, `Bios::yieldsSuspended`), the `[[stubs]]` metadata table (gen_metadata now refuses one), and the emitted-code indirect-call macros. `ps1_guest_call` goes straight to the interpreter. `regress.py`/`cpu_bench.py --cpu interp` still accepted and ignored. Tests deleted only for removed code (`test_stubs.cpp`, 5 `InterpDiffTest`).
- **Review (Opus reviewer):** no runtime regressions (guest-call frames, Branch yield, `noteExternalWrite` before attach, state load, `[[stubs]]`/HLE, IRQ paths all checked). One fix applied on main: `tools/cpu_bench.py` had an empty `--env` left behind, which broke every bench run. Nits (stale comments, unused `OsdBanner::StateNeedsInterp`) go to step 7.
- **Evidence (main):** merge f279bc3. Guard 0. `build/game` and `build/tests` reconfigured; unit tests 1738 passed (binary 23:38:07 > merge 23:37:46). Full regress interp `-j 6`: 59/59 in 222 s, no card fallbacks. Worker smoke: title (`runs/20261208-233258-archive6`, no census findings) and New Game to the first fight (`C:\tmp\archive6_newgame.png`); `check_no_game_code.py` OK.
- **Left:** step 7 (docs and comments, dispatched). `binary_path` residency for release builds still open.


## Merge, 2026-12-08 (76): controller prompts setting, button icon override, Xbox fallback for unknown pads
- **What:** user decision (2026-12-08): the game never picks the Generic icons on its own. `padFamilyFromSdlType` maps every pad SDL can't classify to Xbox (the user's 8BitDo XInput pad showed Generic); the tracker's default family is Xbox. New Settings > Controller rows "Button prompts follow" (last device / always controller / always keyboard) and "Button icons" (Automatic / Xbox / PlayStation / Nintendo / Generic); both apply live to the in-game icon swap and the port's menus, saved as `[prompts] follow` / `icons` in settings.toml; controls.toml accepts `icons` too. The Controller page always exists now (6 pages). English strings only.
- **Evidence (main):** merge 5a09475. check_strings 273 ids, 0 problems (missing translations are notes while on hold). Guard 0. Unit tests 1743 passed (binary 23:21:22 > merge 23:21:13). Full regress interp `-j 4`: 58/59; `title-no-sound-vibration` failed because the worker's script edit pressed down once, but Vibration is the third row: fixed (`down,down`), rerun alone with `--strict-state`: pass. Contact sheet `C:\tmp\controller_next.png` (Controller page at Automatic and Generic). Worker smoke: settings.toml got `[prompts] icons = "generic"`.
- **Left:** not tested on a physical pad (user's 8BitDo should now get Xbox icons; please confirm). The two in-game frames of the contact sheet show no prompt, so the swap isn't visually proven there (logs: "[icons] repainted 12 slots (xbox)" / "(playstation)"). D-pad and Start/Select pill icons not mapped yet.


## Merge, 2026-12-08 (74, 75): Settings rows verified; recompiler archive step 5 (Android)
- **74 (Settings toggles):** both rows already existed: Gameplay > Hold menu for map (on/off) + Hold time (100-3000 ms, default 500), `[game] hold_menu_for_map(_ms)`; Video > Dithering (Original / High-res dither), `[display] dithering`; both apply live. Adds test `SettingsMenu.HoldMapTimeSteps`; ticks the Map shortcut and Smooth gradients items. Contact sheet `C:\tmp\settings_toggles.png` (rows at both values; Hold time greys out when off). Persistence checked in a scripted run. Not shown: a visible dither difference (the captured title scene has no gradient; covered by `GpuInternalResTest.HighResDitherIsFinerAndLeavesVramAlone`); not confirmed that the hold opens the menu when the shortcut is off (map-field-hold-triangle with it off never reaches the map, as expected).
- **75 (archive step 5):** Android is one interpreter build: `productFlavors`/`flavorDimensions` and `-DPS1RECOMP_USE_STUB` gone from android/app/build.gradle; tasks `assembleDebug`/`assembleRelease`. `tools/android.py --flavor` hidden (interp ignored, recomp exits naming the archive tag); package_release.py builds `--release` and reads `apk/release/app-release.apk` (untested: needs a release build). docs/android.md, releasing.md, release.yml comment updated. Worker: `android.py build --abi x86_64` BUILD SUCCESSFUL, `check-no-game-code` 0 recompiled names in libItinerantTale.so.
- **Evidence (main):** merges 2b87364, 3c8835b. Guard exit 0. Unit tests 1740 passed, 1 skipped (binary 23:16:07 > merge 23:16:01). Full regress interp `-j 4`: 59/59 in 273 s, no card fallbacks.
- **Also:** `tools/check_strings.py`: an id missing from a translation is a note, not a failure, while non-English work is on hold (`TRANSLATIONS_ON_HOLD`); the runtime falls back to English. Needed so new English strings (controller worker) can pass regress.


## Merge, 2026-12-08 (73): recompiler archive step 4, recompiler and analyzer sources deleted
- **What:** deleted `ps1recomp/ps1Recomp/`, `ps1Interface/`, `tools/`, `configs/`, the subtree's ARCHITECTURE/ISSUES/CONTRIBUTING, `ps1Test/recompiler/` and `pipeline/`, 7 analyzer tests and the `ps1Runtime_e2e_tests` block: 100 files, ~64k lines. Kept: `ps1recomp/LICENSE`, `third_party/` submodules, `ps1Analyzer` trimmed to `elf_parser` (main_host.cpp uses it). `ps1Runtime` now links toml11 directly. THIRD_PARTY.md says what remains, that the subtree is frozen, and that tag `archive/recompiler-2026-12-08` is the source offer.
- **Evidence (main):** merge 6d6ec6e. Guard exit 0. `build/game` and `build/tests` reconfigure; unit tests 1739 passed (binary 23:00:31 > merge 23:00:25). Full regress interp `-j 6` (unattended window, two workers also running): 59/59 in 458 s with 10 card fallbacks; the 10 rerun with `--strict-state -j 2`: 10/10 in 231 s, so load-related. Worker: fresh configure+build OK, ELF parser tests 31 passed, smoke reaches the title, `check_no_game_code.py` OK.
- **Left:** step 5 (Android single flavour, dispatched), step 6 (runtime Backend::Recomp, reviewer pass), step 7 (stale "ps1Recomp" comments in gte.h, psyq_hle.h, psyq_registry.h, main_host.cpp, ps1_runtime_macros.h, recompiled_out_stub.cpp, config.cpp; docs/ and README still describe the recompiler). `PS1RECOMP_GOOL` untouched.


## Merge, 2026-12-08 (72): recompiler archive step 3, stub build only; regen.py removed
- **What:** the `ITINERANT_GAME_CODE` option and every recompiled-output branch are gone from the root, ps1Runtime and android/app CMake; the root forces `PS1RECOMP_USE_STUB=ON`. Removed `tools/regen.py`, `dispatch_targets.py`, `gen_overlays.py`, `configs/extra_functions.txt`, `local_jumps.txt`, `overlay_functions.txt`, `generated/vagrant_story_overlays.toml`, `docs/notes/dispatch-targets.md`. Metadata now comes from `python -I tools/gen_metadata.py`, then cmake. CLAUDE.md (two lines: regen → gen_metadata), smoke-runner/implementer agents, building/README/releasing/android docs and package_release.py updated; `android.py` recomp flavour exits "archived".
- **Evidence (main):** `build/game` reconfigured fresh. Unit tests 1739 passed (binary 22:36:56 > merge 22:36:50). Full regress interp `-j 2`: 59/59 in 483 s, no card fallbacks. Worker: a fresh configure+build from an empty dir succeeds (160/160); 30 s smoke shows the title with Config / New Game / Continue.
- **Left:** step 4 (delete ps1Recomp, ps1Interface, analyzer sources/tests/CMake), step 5 (Android single flavour; gradle `recomp` flavour still listed), step 6 (runtime Backend::Recomp, reviewer pass), step 7 (docs: stale gen_overlays/overlay_functions mentions in overlays.md, room-sweep.md, international.md, a regress.toml comment; check port-maps/vagrantstory_recomp.md). A fresh worktree still needs one manual `cmake -S . -B build/game -G Ninja -DCMAKE_BUILD_TYPE=Release` before `smoke.py --build` (as before).


## Merge, 2026-12-08 (71): recompiler archive step 2, analyzer-free metadata generator
- **What:** new `tools/gen_metadata.py` writes `generated/vagrant_story_recomp.toml` (same path; 198 KB → 42 KB) from `configs/*.txt` (entry hooks, idle loops, patches, pump_only, hle enable/disable, overlays), `tools/vsmap.py`, and the new frozen `configs/psyq_matches.toml` (136 PsyQ library matches + 13 stubs; names and addresses only). It imports neither the analyzer, `gen_overlays.py` nor `dispatch_targets.py`. Dropped tables the interpreter never reads (functions, local_jumps, skips, passthroughs, stats, binary, overlay_dispatch). `tools/diff_metadata.py` compares the interpreter tables per address: hle_functions, entry_hooks (33), idle_loops, pump_only, patches, stubs, overlays all identical. `port_release.py --coverage` now exits with a reason (needed `[[functions]]`). Step 1 (tag `archive/recompiler-2026-12-08`) pushed earlier; step 0 baseline (stub build): 59/59, 744 s, 5 card fallbacks on load.
- **Evidence (main):** generator re-run reproduces the tracked toml (only `binary_path` differs when written elsewhere: it is relative to the output). Guard clean. Unit tests 1739 passed (binary 22:11:03 > merge 22:10:49). Full regress interp `-j 2`: 59/59 in 626 s, no card fallbacks.
- **Left:** `regen.py` still exists and would overwrite the trimmed toml if run (step 3 deletes it; use `gen_metadata.py`). The `binary_path` residency problem for release builds needs a runtime change (fingerprint from the disc), noted in the plan for step 6 or its own item. Next: step 3 (flip builds, drop regen.py and recomp-only configs).


## Merge, 2026-12-08 (70): title label reads CONFIG (user feedback)
- **What:** the composed title-wheel label is now CONFIG instead of SETTINGS, which had squashed "ngs". Built at run time from the user's disc with no compression: "CON" is one verbatim cut of CONTINUE (the big C and o overlap in the art), f is CONTINUE's small e with its bottom bar removed, i from CONTINUE, g is NEW GAME's big G at one uniform scale (14/22) to the small-cap height; centred by ink in the 128-texel slot. Ring, CLUT rows, VRAM "built" check, isBase gating and save-state handling unchanged; log lines still say "SETTINGS entry". Unit test also checks centring.
- **Evidence (main):** unit tests 1739 passed (binary 21:44:23 > merge 21:44:09). Full regress interp `-j 2`: 59/59 in 654 s, no card fallbacks. `C:\tmp\title_config.png` (local): 1x/3x real frames with CONFIG unselected and selected; 6x CONFIG vs the game's CONTINUE (6x rows from a Python copy of the algorithm).
- **Left:** the g is narrower than o/n (uniform scaling can't widen it); sent to the user.


## Merge, 2026-12-08 (69): in-game Settings bar follow-ups
- **What:** the bar's label goes through the text pack (`vs_text_translate()`, cut to 30 bytes), so packs translate it; the bar is inert while `vs_battle_menuState.loading` (0x800F51C3, from rood-reverse names) is set, so it can't be reached or opened before MAINMENU draws it; the ten-row late-game menu was checked with a temporary cheat (bar at y=178, bottom ~191; the info box sits at ~208 in a separate frame, never seen together). 3 new unit tests. No reviewer pass (small input gate + text lookup).
- **Evidence (main):** unit tests 1739 passed (binary 21:32:54 > merge 21:32:40). Full regress interp `-j 2`: 59/59 in 643 s, no card fallbacks. `C:\tmp\menubar_nits.png` (local, VRAM dumps): EINSTELLUNGEN from a scratch German pack; ten-row menu with the bar last. Unverified: the other draw buffer in the ten-row dump shows the bar alone (likely a stale back buffer mid slide-in).


## Merge, 2026-12-08 (68): JP overlays load at 0x80069000; ported addresses fixed
- **What:** the Japanese disc's TITLE, BATTLE and ENDING overlays load at 0x80069000, not the USA 0x80068800, but `tools/port_release.py` reused the USA `ram_base`, so every ported JP TITLE/BATTLE address was 0x800 too low and the title hook never fired. The tool now takes each release's base from the `find_overlay_base.py` vote (only a confident vote within 0x4000 of the USA base) and writes it to the toml. Regenerated `generated/SLPS-02377.toml` (vs_title_menu 0x800708A0→0x800710A0, title_wheel_return →0x80071E48, title idle loop, 3 BATTLE save-anywhere patches, battle_exec_return →0x8007A110, two load_turbo words, all +0x800); the three EU tables only gain three USA-only markers. No runtime code changed. No reviewer pass (tool-derived address data).
- **Evidence (main):** unit tests 1736 passed (binary 21:17:32 > merge 21:17:17). Full regress interp `-j 2` with rebuild: 59/59 in 648 s, no card fallbacks. Worker smokes: JP title → F1 → Settings opened/closed three times, no crash; EU same. `C:\tmp\jp_title_settings.png` (local): JP (top) and EU (bottom) titles with the Settings hint (the paused menu isn't in the window shots; logs are the proof).
- **Left:** JP `skipintro` patch 0x8006F634 still "code changed", unported (as before).


## Merge, 2026-12-08 (67): Settings bar on the in-game COMMAND menu
- **What:** an eleventh COMMAND row (item 10) labelled SETTINGS below the last row, drawn by the game's own menu code (font, slide-in, bar gradient, cursor, sounds); the label is plain text codes, no art. Down past the last row / Up past the first reach it; Circle opens the port Settings over the paused game, Back returns with the bar still selected. Item written straight into guest RAM (calling the guest setMenuItem from the hook corrupted memory while MAINMENU loaded). USA only. New `vs_menubar.cpp`, checkpoint settings-ingame-bar (controller input only).
- **Reviewer (Opus):** no blockers; item 10 fits the 0xB24 menu buffer (40 x 0x40 items), cursor/wrap match the game's code with all ten flags, save states hold (state lives in guest RAM), inert on JP/EU. Fixed here: a cancel landing in the same frame as a confirm on the bar now hides the confirm (the game checks confirm first and would open the parked row); +1 unit test. Nits left: bar selectable for the short window while MAINMENU loads; late-game ten-row layout (bar at y=178) not screenshotted; the label skips the text-pack translation hook.
- **Evidence (main):** regress.toml conflict with merge 66's checkpoints resolved by keeping both. Unit tests 1736 passed (binary 20:54:50 > merge 20:54:35). Full regress interp `-j 2`: 59/59 in 761 s; card fallbacks classic-chest, cutscene-16x9, debug-menu-off, map-tap-menu while a finished worker still ran games; all 4 pass alone with `--strict-state` (73 s). `C:\tmp\ingame_settings_bar.png` (local): SETTINGS next to QUICK MANUAL at 1x/3x, unselected and selected, and Settings open over the paused game.


## Merge, 2026-12-08 (66): title wheel is NEW GAME / CONTINUE / SETTINGS; game flags from Settings
- **What:** SOUND and VIBRATION are gone from the title wheel: a six-slot ring {0,1,2,9,8,3} carries the three entries twice, so spacing and animation are the game's and the fade-in matches the ring for either default (NEW GAME or CONTINUE). Settings → Audio gets Sound (Stereo/Mono) and a new Controller page gets Vibration, both written to the game's own `vs_main_settings` (0x80060020: monoSound +0x0A, vibrationOn +0x0B); on close the hook calls the game's setMonoSound 0x800468BC, Sound_SetCdMixVolume(0x7F) and vibrationOnEffect 0x800438C8 as the original submenus do (USA only). New de/es/fr/it strings are the worker's own translations. Checkpoints title-no-sound-vibration, title-continue-cancel.
- **Reviewer (Opus):** addresses and calls verified against TITLE/BOOT. Fixed by an implementer (2139315): the guest calls ran on JP/EU discs (portable hook, USA addresses) → now `isBase()` only; the SETTINGS label stayed stale after CONTINUE → cancel → now judged from VRAM content; fade-in showed NEW GAME twice → new ring. The fixer also found the SETTINGS text used an empty palette row (one CLUT row per slot) and fixed it.
- **Evidence (main):** unit tests 1726 passed (binary 20:45:33 > merge 20:45:28). Full regress interp `-j 2`: **58/58 in 478 s, no card fallbacks**. `C:\tmp\title_no_sound.png` and `C:\tmp\title_wheel_fix.png` (local): fade-in NEW GAME / CONTINUE / SETTINGS, label correct after CONTINUE-cancel. With Settings open the SETTINGS row shows only its glow (probably the game's confirm flash; not checked).
- **Left:** the Japanese disc's title hook never fires (ROADMAP known issue, pre-existing); states saved by builds before this merge may show a stale wheel until the next title visit.


## Merge, 2026-12-08 (65): bad-dump notice at boot
- **What:** a bad dump from PS1_DISC, the command line or the saved path gets an on-screen notice (the First Boot page's text, five languages) at the top of the picture until a key or button is pressed; not shown again for that image (`game_assets/disc_notice.txt`, keyed by path/size/mtime). Good and unknown releases show nothing. `BackgroundVerifier::takeOutcome()` hands over the cached or freshly hashed verdict. 3 new unit tests. (Worker `worktree-agent-a416e5cd756822b56`, committed 15:09, no report; merged from git.)
- **Evidence (main):** unit tests 1725 passed (binary 19:38:30 > merge 19:38:08). Full regress interp `-j 2`: 56/56 in 738 s; card fallbacks every-submenu and quick-manual-icons-modern with two worker agents running; both pass alone with `--strict-state` (2/2, 19 s). `C:\tmp\bad_dump_notice.png` (local): the warning box over a bad.cue boot.
- **Handoff done:** all four scheduled-run workers merged (62-65) and their worktrees removed; `agent-af2fd51fcf05f816f` (merge 64's fix) still locked, remove later.

## Merge, 2026-12-08 (64): SETTINGS as a fifth entry of the title wheel
- **What:** slot 8 of the title's ten text slots becomes SETTINGS. Its 128x32 label is composed at run time from letters of the game's own NEW GAME / CONTINUE / SOUND pictures on the user's disc and painted into VRAM; its glow is the VIBRATION glow. A VSync entry hook in the wheel loop rotates a five-slot ring like the game's own code (new `psyq_entry_hook_set_reg`). Cross/Start opens the port Settings; Back returns. USA disc only; the "△ Settings" hint hides while the entry is up. Checkpoint settings-title-entry. (Worker `worktree-agent-ae6cf3617d4e4974f`, committed 12:34, no report; merged from git; CMakeLists test-list conflict with merge 63 resolved by keeping both.)
- **Reviewer (Opus):** normal play checked against the TITLE disassembly and fine; two save-state bugs (host `g_e` not reset on load, so a SETTINGS-labelled row could start NEW GAME or Cross/Start be swallowed for ~55 min; a state saved in the Sound submenu restored swapped RAM with the host flag off). Fixed by an implementer (cb7cc34): `vs_title_load_state()` from `loadHost`, swap derived from RAM, quiet window bounded to 1..20 VBlanks; 3 unit tests. Nit left: the hook sits on BOOT `VSync`, so every VSync pays the hook lookup.
- **Evidence (main):** unit tests 1722 passed (binary 19:26:54 > merge 19:26:41). Full regress interp `-j 2`, machine otherwise idle: 56/56 in 627 s, no card fallbacks (the run before the fix, with the fix worker's regress alongside, had 4 load-related fallbacks). `C:\tmp\title_settings.png` (local): composed SETTINGS label vs the game's VIBRATION/CONTINUE at 1x/3x/6x. `C:\tmp\title_settings_state.png` (local): Sound submenu, STATE 1 SAVED/LOADED, then the wheel with SETTINGS and NEW GAME both present.
- **Left:** in-game main-menu Settings bar; removing SOUND/VIBRATION from the title (ROADMAP).

## Merge, 2026-12-08 (63): text-pack auto-wrap for speech balloons
- **What:** `tools/text_wrap.py` checks (and can pre-wrap) pack lines against each balloon's width, read from event-script opcodes and the game's glyph widths on the disc. At run time `PS1_TEXT_WRAP=1` or `#autowrap` in a pack re-flows pack strings per balloon at word boundaries (`vs_text_wrap.cpp`; docs/notes/text-packs.md). 8 new unit tests. (Worker `worktree-agent-a9caedadd0c5e8fc6`, committed 12:31, no report; merged from git.)
- **Evidence (main):** unit tests 1717 passed (binary 18:51:43 > merge 18:51:21). Full regress interp `-j 2`: 55/55 in 615 s, no card fallbacks. `C:\tmp\textwrap.png` (local): top row unwrapped lines run out of the balloons; bottom row wrapped lines fit. In the small two-row balloon ([763]) the third wrapped line falls below the balloon: documented behaviour (never adds pages; warns, and the checker flags it). Parked as a question.

## Merge, 2026-12-08 (62): 16:9 checkpoints pass from the save state
- **What:** `[script] vsync=` button lines now use the script clock over a state load, as waits and shot names already did, so regress maps pixel windows to the right shots (map-field-button-16x9). cutscene-16x9 starts from a state made at the load cinematic; a loaded state logs a cutscene already on. map-field-no-trails drops `no_state`. (Worker `worktree-agent-a223771dcb8b9c424`, committed 11:50, never filed a report; merged from git.)
- **Evidence (main):** unit tests 1709 passed (binary 18:42:40 > merge 18:42:32). Full regress interp `-j 2`: **55/55 in 468 s, no card fallbacks** (was 2 fallbacks, 738 s). `C:\tmp\state16x9.png` (local): 16:9 field with the command menu.

## Merge, 2026-12-08 (61): rect (sprite) vertices are 11-bit signed
- **What:** `executeRect` uses `polyCoord()` (sign-extend from 11 bits, then the drawing offset), as merge 59 did for polygons; the draw-area classifier's vertex lambda was still int16 for polygons and rects and now uses it too. 3 new rasteriser tests (x=-8, word 0x07F0 -> -16, bits above 10 ignored). No fuzz hash changed. No reviewer pass: same helper the merge-59 reviewer checked.
- **Evidence (main):** unit tests 1709 passed (binary 18:03:29 > merge 18:03:10). Full regress interp `-j 2`: 55/55 in 738 s; card fallbacks cutscene-16x9, map-field-button-16x9 (known). `C:\tmp\rect_sext.png` (local): title logo, menu and Settings badge in place.
- **Cleanup:** worktrees of merges 60 and 61 removed with `tools/prune_worktree.ps1`; 162 GB free.

## Merge, 2026-12-08 (60): input replay in bug reports
- **What:** a 5-minute RAM ring of per-VBlank pad words (`report_rings.h`, 18000 x 8 bytes, no allocation). Every F12 / L3+R3 / script / hang / crash report writes `inputs.txt`, a one-line `PS1_INPUT_SCRIPT`; summary.txt carries the replay command. Buttons only (no analog axes). 5 new unit tests.
- **Evidence (main):** unit tests 1706 passed (fresh `build/tests` binary, 17:40 > merge 17:40:23). Full regress interp `-j 2`: 55/55 in 763 s; card fallbacks cutscene-16x9, map-field-button-16x9 (known; the 16:9 state-load worker is on it). Agent's A/B: replaying run A's inputs.txt reaches the same final zone/room/control state. `C:\tmp\input_replay.png` (local).
- **Cleanup:** 21 merged worktrees removed (86 -> 140 GB free). The Git Bash junction check quoted wrong and found none, so `git worktree remove --force` ran with the junctions in place; git did not follow them (ISO 4.8 GB, external, game_assets checked afterwards; `extracted/` is a filtered extraction, last changed 08:58). New `tools/prune_worktree.ps1` removes every reparse point and checks before deleting; runbook step 2 uses it.
- **Left:** replay from a mid-game save state; analog axes.

## Merge, 2026-12-08 (59): polygon vertices are 11-bit signed
- **What:** `polyCoord()` in gpu.cpp sign-extends polygon X/Y from 11 bits before the drawing offset, in all 8 triangle/quad executors, as lines already did (psx-spx). The reviewer pass found that the classifier and sub-pixel map still read 16-bit coordinates; fixed on the branch (836e593), so the widescreen/HUD bounds match the rasteriser. 3 new rasteriser tests. The true-colour fuzz hashes were re-pinned: fuzzDraw x up to 1183 now wraps negative, as on hardware.
- **Evidence (main):** unit tests 1701 passed. Rebuilt in `build/tests`: the earlier "1692" for merge 58 came from a stale test binary, and both merges are covered now. Full regress interp `-j 2`: 55/55 in 830 s; card fallbacks: cutscene-16x9, map-field-button, map-field-hold-triangle. `C:\tmp\poly_sext.png` (local).
- **Follow-up (ROADMAP):** `executeRect` still decodes sprite coordinates as 16-bit.

## Merge, 2026-12-08 (58): save-state pad chord gate
- **What:** new `runtime/input/state_chord.h` (StateChordGate): the Select+L1/R1 save-state chord is hidden from the game until every button is up. A lone Select is held back 150 ms, then passed to the game 80 ms later, so a plain tap still works. 6 new unit tests. The "STATE n SAVED/LOADED" banners already existed, so they needed no change.
- **Evidence (main, single-thread loop):** the 5 checkpoints that fell back to the card on the branch were rerun alone with `--strict-state`, all from the save state: 5/5 on main and 5/5 on the merge. Unit tests: see merge 59 (stale binary here). Full regress interp `-j 2`: 55/55 in 807 s; card fallbacks under load were debug-menu-actions, debug-menu-warp, instant-chest-triangle and snowfly-forest-map. `C:\tmp\savestate_osd.png` (local).
- **Left:** the controller chord itself is only unit-tested, because scripted runs use script tokens.

## Merge, 2026-12-08 (57): MPD rooms increment 3, depth ordering + near-plane clip
- **What:** per-target 1/z buffer for the replacement room (`GPU::roomZ_`); later game triangles depth-test against it via GTE-captured per-vertex 1/z. Near-plane clip (`clip::nearPlane`, kNear 8) in `rasterModel`. `PS1_ROOM_LEGACY=1` restores the old path for A/B. The agent did a reviewer pass; its #1 fixed, #2/#3 documented in docs/notes/model-replacement.md.
- **Evidence (main after merge):** unit tests 1692 passed; regress interp 55/55 (-j 2, 786 s; card fallbacks cutscene-16x9, map-field-button-16x9 as before). `C:\tmp\mpd_depth.png` (local): Ashley hidden behind replacement pillars; the pillar at the screen edge is no longer lost.
- **Left:** replacement characters/weapons don't read the room buffer (dispatched); RAM-scan cost not measured (needs the machine alone).

## Merge, 2026-12-08 (56): runtime MPD room replacement + test-room pack
- **What:** a pack's `models/room_<key>.gltf` replaces a loaded MPD room, matched by a polygon-corner content key in RAM (same on disc and in RAM; Wine Cellar MAP009 key `8811e30267632754`). `GPU::roomPoly` draws it at the frame's first room polygon with the camera GTE state; display-only targets only, so 1x VRAM, collision and logic stay original. Procedural pack `assets/texture_packs/test-room/` (`tools/make_test_room.py`; only a hash and a floor bounding box come from the game). New checkpoints `room-pack-on/off`. Agent did one reviewer pass on the GPU change; fixes applied.
- **Evidence (main after merge; regress.toml conflict with `rumble-fight` resolved by keeping both):** unit tests 1688 passed; regress interp 55/55 (-j 2, 619 s; card fallbacks: cutscene-16x9, map-field-button-16x9, as before; being fixed by in-flight item 1). `C:\tmp\mpd_runtime.png` (local): original room vs yellow/cyan tiles, magenta wall, grey pillars behind Ashley.
- **Left:** depth ordering, near-plane holes (dispatched), per-group visibility, moving parts, semi-transparency, huge-room perf.

## Merge, 2026-12-08 (55): ECM index in the background; ECM images open without waiting for it
- **What:** the ECM chunk index builds on a background thread (published every 1 MB or 4096 chunks; exceptions caught). `ByteSource::lazySize()` + a lazy last segment in `SegmentedImage` (resolved once, `call_once`) let raw/cue/ccd ECM images open at once; CCD with `.sub`, MDS and a cue's non-last ECM file still size at open and fail with "(damaged ECM file?)". `ps1disc` fails on a truncated ECM (exit 3); VirtualFs logs the error on the first failed read.
- **Review:** two reviewer passes ("ship after fixes" both times: terminate on exception, start-up still blocking; then damaged ECM opening silently), all items fixed on `worktree-agent-a11aa8187be1b7190`, which supersedes `ab2faa179a2b1d1ec`.
- **Evidence (main after merge):** unit tests 1686 passed, ECM tests ×10 clean; regress interp 53/53 (-j 2, 953 s; card fallbacks this run: debug-menu-actions, debug-menu-warp, modern-chest-save-screen, past-the-wyvern, snowfly-forest-map; the set changes every run under load). User's ECM, open + read sector 16: 1.5 ms (was 112 ms warm, 1536 ms cold). `C:\tmp\ecm_lazy.png` (local): ECM boot to the title.

## Merge, 2026-12-08 (54): Ashley's position in bug reports; bad-dump warning on the First Boot game-files page
- **Player position:** `vs_battle_actors[0]` (0x800F1928) +0x44 → EntityBase*, x/y/z s16 at +0x1C/+0x1E/+0x20 (y = height), facing s16 at +0x26 (4096 = full turn). state.csv gains `x,y,z,facing`; summary.txt an `Ashley:` line. Evidence in `docs/notes/bug-reports.md` (Wine Cellar walk: position moves only while a direction is held, y stays 0, facing follows travel). `C:\tmp\player_pos.png` (local).
- **Disc errors:** a bad dump or 2048-byte ISO shows a warning with "Choose it again to play anyway"; unreadable/unsupported/wrong-game/truncated images still block with the reason. `verifyImageNow()` uses the cached verdict in `game_assets/disc_verify.txt`. Strings in all five languages. `C:\tmp\disc_errors.png` (local).
- **Evidence (main after both merges):** unit tests 1680 passed; check_strings 0 problems; regress interp 53/53 (-j 2, 890 s; card fallbacks this run: cutscene-16x9, debug-menu-warp).
- **Left:** a bad dump supplied via `PS1_DISC`, the command line or the saved path is only logged; the first check of an uncached image hashes about 750 MB inline (a few seconds' freeze); the reader's own error text stays English.

## Merge, 2026-12-08 (53): force feedback increment 1 (DualShock rumble → SDL rumble)
- **What:** the game's actuator bytes (VS port-1 record, `[input] rumble_actuator_addr` in configs/vagrant_story.toml; libpad never runs its SIO 0x42 exchange under the HLE BIOS) and the SIO 0x42 path drive `SDL_GameControllerRumble` (large → low-frequency, small → high-frequency), 150 ms timeout on one steady clock, `settings.toml [controller] rumble/rumble_strength`, `PS1_RUMBLE*`. New regress checkpoint `rumble-fight`. Docs: `docs/notes/input.md` "Rumble".
- **Review:** reviewer "ship after fixes" (two clocks, hard-coded address, pad gate, stray diagnostic), fixed on `worktree-agent-a701cb0d05d3776ac`. The pad gate is "no pad" rather than analog/DualShock: nothing sets the emulated pad type, yet the game drives the actuator.
- **Evidence (main after merge):** unit tests 1679 passed; regress interp 53/53 (-j 2, 919 s). The checkpoints that pass only from the card vary between runs under load (this run: every-submenu, map-field-button, map-field-hold-triangle, snowfly-forest-map). Sword hits give large-motor bursts 0x20-0x80 over about 8 frames. `C:\tmp\rumble.png` (local).
- **Left:** a Settings → Controller row, traps, the game's vibration-off option, Android vibrator, a real-controller test by the user.

## Merge, 2026-12-08 (52): MPD room dumper (model replacement, rooms increment 1)
- **What:** `tools/mpd_model.py` parses MPD room polygons (vertices 2-4 are s8 offsets ×8 from vertex 1) to textured glTF; `tools/dump_models.py --kinds room --room-sample N`, output only in ignored `game_assets/model_dump/rooms/`. Runtime plan in `docs/notes/model-replacement.md` "Rooms (MPD)".
- **Evidence (agent's):** `--verify` round-trips all 421 rooms identically (91 empty MPDs skipped); weapons 418 and characters 657 still pass. `C:\tmp\mpd_model.png` (local): the Wine Cellar rendered from the dump, textured, two views. Tools and docs only, no runtime change, so no regress run.
- **Left:** runtime room replacement + procedural test room; 6 groups with non-identity matrices (moving parts) not applied; semi-transparent polygons not marked in materials.

## Merge, 2026-12-08 (51): host text EFIGS, disc-corruption test; overscan confirmed already done
- **What:** fr/it/de/es translations of all 250 host-text ids (`review = "machine"`), accented menu-font glyphs composed from the original glyphs, language order PS1_LANG > settings.toml `[ui] language` > disc language > English. Settings pages scroll when rows overflow. `tools/test_disc_corruption.py` (entry below). The overscan agent found the toggle already on main (1ed82be) and re-verified it (`C:\tmp\overscan.png`); the ROADMAP item is ticked.
- **Evidence (main after both merges):** unit tests 1671 passed; check_strings 0 problems; disc-corruption test OK (names BATTLE/BATTLE.PRG and BG/001OP01A.FAR); regress interp 52/52 (-j 2, 843 s). `cutscene-16x9` and `map-field-button-16x9` pass only from the card, as before (the in-flight state16x9 agent covers them). Contact sheet `C:\tmp\efigs.png` (local).
- **Left:** Japanese (pixel font), native review, a Settings Language row after the title-menu rework, the French zero-plural form.

## 2026-12-08: corrupted-image check, end to end
- `tools/test_disc_corruption.py` copies the USA raw BIN to a temp dir, flips one byte in each of two files picked by name from `ps1disc ls`, runs `ps1disc verify --db configs/vagrant_story_dumps.toml`, asserts the report and deletes the copy. Skipped when there is no disc image or `ps1disc` binary (CI). Passes locally (8 s). The verifier already named the files correctly, so no code change.
- Report text: `result:  bad dump: bad or modified dump of Vagrant Story (USA): differs in 2 files: BATTLE/BATTLE.PRG, BG/001OP01A.FAR (likely problems in backgrounds, battle engine)` / `2 sectors fail their error check (EDC)`.

## Merge, 2026-12-08 (50): regress starts from_save checkpoints from a cached save state
- **What:** `tools/regress.py` makes one state per fixture (card load, then save) and caches it in `game_assets/test_fixtures/states/`, keyed by exe+card+script hash. `from_save` checkpoints load it at VBlank 1 (`PS1_STATE_LOAD`), before any logo, title or card screen. Card path kept for warp/`load`/`from_card`/`no_state` checkpoints and `--no-state`. A checkpoint that fails from the state and passes from the card is reported as "PASS (card fallback)"; `--strict-state` fails it.
- **Evidence:** per checkpoint 9.7 → 3.0 s (first-fight-menu), 12.0 → 5.1 s (every-submenu), 10.5 → 4.4 s (map-field-button). Early-load proof run `runs/20261208-102258-proof`: state loaded at VBlank 1, first lit frame is the field with the ring menu. Full regress on main after merge: 52/52 (-j 2, 552 s, including first-time state creation).
- **Follow-up:** two checkpoints passed only from the card: `cutscene-16x9` and `map-field-button-16x9` (16:9 setup may not survive a state load). Three are marked `no_state` (l2-shortcut-panel, map-field-no-trails, debug-actions-reload); the minimap one may mean a state misses host-side map state.

## Merge, 2026-12-08 (49): game text dumper, rebuilder and translation packs (increment 1)
- **What:** `tools/dump_text.py` dumps the user's disc to `game_assets/text_dump/` (5804 strings, 202 blocks, byte-identical reimport). `PS1_TEXT_PACK` swaps strings in speech balloons and menu rows, served from a host-text region (disc and RAM untouched). `tools/make_test_text_pack.py` builds a procedural pseudo-localised pack into ignored `game_assets/`. Docs: `docs/notes/text-packs.md`.
- **Reviewer fixes:** the region installs at pack load; entries past the 8 MB cap are dropped; the string scan covers RAM and scratchpad only; save states record the pack identity and warn on a mismatch.
- **Evidence:** unit tests 1667 passed; regress interp 52/52 (-j 2, 512 s). `C:\tmp\textpack.png` (local, interp): a balloon reading "[1205] Tést line 1205" next to the original at the same moment.
- **Left:** line wrapping and width checks; a pack font for glyphs outside the game's Latin set; menu labels and other text paths (the menu-row hook isn't confirmed in a screenshot).

## Merge, 2026-12-08 (48): character (SHP) model replacement
- **What:** glTF replacements matched by SHP content key and posed from the game's own bone GTE states; weapon 16:9 fix. The mannequin test pack is built locally from the user's dump by `tools/make_test_model.py` into ignored `game_assets/` (the first version committed dump-derived bone lengths; removed from history before merge). Reviewer: duplicate-draw on early-stopped walks fixed.
- **Evidence:** unit tests 1659 passed; regress interp 52/52 (-j 2, 512 s). Contact sheet `C:\tmp\modelpack2.png` (local, interp): the mannequin replaces Ashley with a different pose per frame; enemies unchanged; without a pack the picture is the original.
- **Open:** paused redraw isn't gated on "no GTE projection this VBlank" (could draw a stale character); normals can invert under a mirrored transform. The stopped agent's old branch `worktree-agent-a238d91364939e5b7` still holds a local, never-pushed commit with the dump-derived .gltf: delete it with the worktree cleanup.

## Merge, 2026-12-08 (47): Iron sigil app icon set; window title; taskbar fix
- **Icons** (user picked concept A of three): `tools/make_app_icons.py` (procedural) writes `assets/app_icon/`: PNGs 16-512 (16/32 hand-tuned pixel art), a 9-size `.ico` embedded in the exe, a 64x64 SDL window icon, Android adaptive (flagstone background, safe-zone sigil, monochrome layer), legacy square/round and a 512 Play icon. Contact sheet `C:\tmp\app_icons.png` (local). Not checked: a Gradle build with the new res dir.
- **Window title** reads "Itinerant Tale" (read off a live window).
- **Taskbar:** the no-focus windows (`PS1_NO_FOCUS`) had dropped off the taskbar; `WS_EX_APPWINDOW` brings them back. Smoke: both flags set, 0/26 samples with focus.
- **Evidence:** unit tests 1658 passed; regress interp 52/52 (-j 2, 506 s).

## Merge, 2026-12-08 (46): international releases increment 1
- **What:** the disc serial picks the release; EU/FR/DE/JP run on the interpreter with `generated/<serial>.toml` (addresses, names, library names, patch words only). `tools/port_release.py` ports addresses; features that didn't port switch off. Reviewer pass: 3 fixes applied on the branch.
- **Evidence:** unit tests 1658 passed; regress interp 52/52 (-j 2, 509 s; US unaffected). Smoke: EU, FR, DE and JP each log the right `[release]` line and reach the title menu (`C:\tmp\intl.png`, local).
- **Gaps:** only the title was tested (no New Game or save on non-US discs); JP shows no Settings hint (title-wheel hook not ported) and its skip-intro patch didn't port; PAL has no 50 Hz timing and logs a LibCrypt warning; debug tools and the chest/save-list/forest-map/warp extras stay US-only for now. Conservative calls: all four JP serials share one table; non-US is interpreter-only.

## Merge, 2026-12-08 (45): phosphor glow/afterglow, overscan toggle, Motion live preview
- **Branch:** WIP ad2940a finished by an implementer (797ab94); reviewer: no blockers, 3 fixes applied (24e5b90: failed history not retried per frame, GL history before the glow-pass skip, clear barrier covers the render-pass write). Glow default 0.3 kept (ROADMAP asks for "a light value").
- **Evidence:** unit tests 1651 passed; regress interp 52/52 (-j 2, 503 s; interp is now the default CPU). Contact sheet `C:\tmp\crt2.png` (local): glow off / default / overscan on in the Wine Cellar; overscan crops uniformly, no stretch.
- **Not yet checked (needs the machine to itself):** the afterglow trail in motion, the under-0.5 ms at 4K figure (`PS1_GLOW_BENCH`), GL/GLES smoke, the 8 px at 1x overscan figure.
- **Also today:** the recompiled build is mothballed (interp-only testing, archive plan in `docs/notes/recomp-archive-plan.md`); test windows never take focus (`PS1_NO_FOCUS`, 92ea0e5).

## Handoff, 2026-12-08: in-flight worktree branches (DONE: all four merged 2026-12-08, entries 45-49; kept for the history)
**All four were stopped mid-task at the user's request** (token budget).
- None had committed. Their unfinished work is saved as one local `wip:` commit on each branch: unreviewed, unpushed, and not yet compiled or tested.
- Treat each as a starting point. Review it, finish it with one sonnet agent at a time, and verify it before merging.
- If that session has ended, check each branch, merge it (`--no-ff`), run the unit tests plus `regress.py --build` and `--cpu interp`, then log and push. Or delete the branch if it has no commits beyond main.
- `worktree-agent-a008c6e314ba9985a`: phosphor glow / afterglow, overscan toggle, Motion page live preview. Contact sheet `C:\tmp\crt2.png`.
- `worktree-agent-a238d91364939e5b7`: character (SHP) model replacement, plus the 16:9 weapon swing. Contact sheet `C:\tmp\modelpack2.png`.
- `worktree-agent-a66a00a8839ef0560`: game text dumper / rebuilder / translation loader. Contact sheet `C:\tmp\textpack.png`.
- `worktree-agent-abb61d4cb306cf2c6`: international releases increment 1 (detection, hook gating, bring-up). `C:\tmp\intl.png`.
- **Next, after glow merges** (same settings code): ROADMAP "Settings as a real title-menu entry and an in-game main-menu bar".
- **Token rule from now on:** follow CLAUDE.md "Keep token use down".
  - Up to 8 Sonnet agents at once, with at most 2 of them Opus (user decision); in-agent regress at -j 2.
  - The new `implementer` agent (Sonnet) is the default; Opus `general-purpose` only for hard work.
- **Suggested order for the next session:**
  1. **Glow/overscan/Motion preview WIP:** review, finish and merge it. This unblocks the Settings title-entry item.
  2. **Settings as a native title entry and an in-game bar:** if the art can't be matched, keep the hint and show the user side-by-side shots.
  3. **Character models WIP.**
  4. **Game text WIP.**
  5. **International WIP:** it uses the user's US/JP/EU/FR/DE images in ISO/, which stay local.
  6. **Then the rest of ROADMAP Phase 3,** as one small increment at a time.
- **Disk:** `.claude/worktrees/` holds about 80 old agent worktrees (over 100 GB).
  - **Waiting on the user's go-ahead** before any deletion (see Questions).
  - When approved, use the junction-safe method in CLAUDE.md "Worktree hygiene".
  - Remove merged branches' worktrees first; list the unmerged ones for the user.

## Merge, 2026-12-08 (44): release packaging (no releases published)
- **Interp-only build:** `-DITINERANT_GAME_CODE=OFF`, 9.6 MB exe.
- **`tools/check_no_game_code.py`:**
  - symbol scan: dev exe 4860 recomp names, release 0;
  - local byte-window scan against SLUS/overlays: dev fails, release exe/zip/APK pass, planted window caught.
- **`tools/package_release.py`:**
  - Windows zip (5 MB): booted to the Wine Cellar from a clean folder.
  - Inno Setup installer: built, not run.
  - Android interp APK (12.9 MB): not installed.
- **Release workflow:** `.github/workflows/release.yml` drafts a release; never triggered. `docs/releasing.md`.
- **Regress:**
  - recomp 52/52;
  - interp 48/52 under heavy load (5 agents running, 160 s per save test); the 4 failing save checkpoints were rerun at -j 2 and passed 4/4 (31 s), so it was a load flake.
- **Open:** does the packaged exe's overlay-hook gating lose precision without `extracted/`?

## Merge, 2026-12-08 (43): display pacing, Classic Framerate, black frame insertion, latency probe
- **New Settings → Motion page (4/5):**
  - Classic Framerate;
  - Black frame insertion: Off / Full frame / Beam simulation;
  - lit/black ratio at 240 Hz;
  - BFI brightness boost;
  - photosensitivity line.
- **Pacing:** presents are paced to the display only when a Motion option is on; the unpaced path is unchanged.
- **Guest clock:** the VBlank pump uses a high-resolution timer locked 5 ms ahead of each 60 Hz period while paced. This fixes beating against Windows' 15.6 ms tick.
- **Soak (Full frame, Vulkan, 120 Hz, 10 min):**
  - 73,239 refreshes, 0 cadence violations;
  - 4 missed refreshes in 3 events, 2 at load and 1 in the field at 525 s (one doubled lit frame).
- **Classic + Full frame:** 2 lit + 2 black, 30 pictures/s.
- **Simulated only:** 60/180/240 Hz (unit tests).
- **Latency:** guest VBlank → photon about 12.8 ms median paced; at most one frame queued.
- **Evidence:** `C:\tmp\bfi.png` (viewed: Motion page, cadence rows per mode, beam sub-frame), `C:\tmp\present_soak_full.log`.
- **Tests:** 1643 unit tests; regress 52/52 recomp and 52/52 interp.
- **Left:**
  - real 60/240 Hz displays;
  - VRR detection (heuristic + `PS1_VRR=1`);
  - regress latency check;
  - frame counters count per refresh when paced (nit);
  - `PS1_SHOT_WINDOW` stalls paced runs.

## Merge, 2026-12-08 (42): model replacement increment 1 (weapons)
- `tools/dump_models.py`: WEP → skinned glTF (joints `bone<N>`) into ignored `game_assets/model_dump/`; all 418 WEPs reload identically (106 texture keys).
- Runtime `model_replace.{h,cpp}` (cgltf v1.14, MIT, in THIRD_PARTY.md):
  - WEP found in RAM from a projected vertex.
  - Per-bone GTE matrices captured, so the model is skinned per bone (blade bone about 15.5° off the grip).
  - Drawn at the weapon's OT position in the N× shadow and wide buffers; 1x VRAM unchanged.
- Original procedural lathed sword in test-checker replaces the Wine Cellar weapon (95860e76b39dec9f).
- **Evidence:** `C:\tmp\modelpack.png`, viewed.
  - 4:3 3x: held and follows the hand through a swing.
  - 16:9: held, but no swing in the captured frames.
  - No pack: original blade unchanged.
- **Tests:** 1627 unit tests; regress 52/52 recomp and 52/52 interp. Note: the merge was pushed together with a ROADMAP commit before these suites finished; they passed afterwards.
- **Left:**
  - a 16:9 swing check;
  - non-ASCII pack paths;
  - normals under non-uniform scale;
  - characters (SHP) and rooms (MPD).

## Merge, 2026-12-08 (41): texture replacement increment 2
- **Widescreen sprites** use replacements: every ready pack hit drawn (Wine Cellar 616797/616797, fight 1008336/1008336).
- **Async loading:** pack index/decode on workers; entering the Wine Cellar with a 737-key 4x pack went from 116 ms worst frame to 41 ms (normal 30 fps rhythm), with 0.5 ms of pack work on the game thread. `PS1_TEXTURE_PACK_SYNC=1` restores the old path.
- **Disc dumper:** WEP/SHP/ZUD/MPD textures with runtime-equal keys (Ashley `00.SHP`, Wine Cellar weapon `10.WEP`, 13/13 room keys); 421 MPDs parse exactly.
- **Pack tools:** `tools/texture_pack.py` index/validate/procedural; `docs/texture-packs.md` author guide.
- **Evidence:** `C:\tmp\texpack2.png`. 1623 unit tests; regress 52/52 recomp and 52/52 interp.
- **Left:** model textures are keyed any-CLUT (weapon palettes are built at runtime); no weapon/character names in the index; decoded pictures stay resident; model (glTF) increment.

## Merge, 2026-12-08 (40): texture replacement increment 1
- **Runtime dump:** `PS1_TEXTURE_DUMP=1` or the debug menu writes `game_assets/texture_dump/<tex>_<clut>.png`, keyed by content hash (upload rect + mode + CLUT), not address.
  - Keys are stable across runs and room reloads. Wine Cellar 57 keys; first fight 299; 94% of textured prims covered.
- **Packs:** `texture_packs/<pack>/<key|tex>.png` at 1x-8x; Settings → Video "Texture pack" (live). Shows at 2x+ and on widescreen 3D polys; 1x VRAM untouched.
- **Cost (3x):** 6.2 → 7.1 ms per VBlank shadow pass.
- **Disc dumper `tools/dump_textures.py`:** TIM + ZND; 784 TIMs round-trip byte-identical. ZND keys equal the runtime keys.
- **Procedural test pack** `assets/texture_packs/test-checker/` (MANIFEST entries); viewed: generated checkerboards with hash labels.
- **Evidence:** `C:\tmp\texpack.png`. 1620 unit tests; regress 52/52 recomp and 52/52 interp.
- **Left:**
  - widescreen sprites don't use replacements;
  - WEP/SHP/MPD texture formats;
  - first-use PNG decode on the game thread;
  - texture-window mask nit;
  - the model increment.

## Merge, 2026-12-08 (39): 16:9 minimap cube
- **Cause:** a leftover wide buffer at VRAM (512,16) overlapped the (320,0) game buffer, so `GPU::currentSlot()` sent every other minimap draw into it. It now prefers an exact corner match, then the buffer being drawn, then the last shown.
- **Minimap "+" marker** now moves with the anchored minimap.
- **Evidence:** `C:\tmp\minimap_ws.png`: cube in all 188 field shots, bbox 30x34 at 16:9/21:9/4:3. New "minimap cube anchored" check in map-field-button-16x9.
- **Tests:** 1612 unit tests; regress 52/52 recomp and 52/52 interp.
- **Left:** for at most one frame right after a save-state load, the overlapping-buffer choice can go to the displayed buffer.

## Merge, 2026-12-08 (38): geometry precision increment 2
- **Two-point tags:** the tag table keeps both points per SXY word and the GPU picks the nearest depth, so near walls are precise. GTE divide overflow keeps the console position.
- **Crack fix:** untagged vertices stay on their whole pixel while the rest stays sub-pixel. Cracks per frame (`PS1_PGXP_PROBE` + `tools/pgxp_holes.py`): fight 40.4 → 0.2, cellar 5.7 → 1.2.
- **Coverage:** Wine Cellar / Snowfly / map 3D now 100%; fight 99.7% (rest off-screen); cutscene 99.98%.
- **Evidence:** `C:\tmp\pgxp2.png`. 1612 unit tests; regress 52/52 recomp and 52/52 interp.
- **Found (pre-existing):** in 16:9 the minimap cube is missing from many wide frames, to fix next.

## Merge, 2026-12-08 (37): geometry precision increment 1 (Clean default)
- **Precise vertices:** RTPS/RTPT keep a sub-pixel fraction and depth keyed by the SXY word value (works through register/scratchpad/$gp copies on both CPUs).
- **Renderer:** only all-vertex matches get precise X/Y and perspective-correct UV in the N× shadow and the wide buffer; 1x VRAM unchanged.
- **Setting:** Settings → Video "Geometry" Clean/Original; `PS1_PGXP`, `PS1_PGXP_AB` for A/B.
- **Coverage and cost:** Wine Cellar at 3x: 99.1% of 3D polys precise; shadow pass 3.3 → 4.2 ms/VBlank.
- **Evidence:** `C:\tmp\pgxp.png`. 1604 unit tests; regress 52/52 recomp and 52/52 interp.
- **Left:**
  - up to ½-px gaps at precise/whole-pixel polygon borders;
  - near-camera wall quads from a non-RTPS emitter stay whole-pixel;
  - untested: wide-buffer precise, frozen-packet reuse, winding swap;
  - Clean is also the default for other games in the shared runtime.

## Merge, 2026-12-08 (36): save-state polish; Android touch layout
- **FMV after load:** not stale (the frame matches the saved one).
- **Save states:** the Select+L1/R1/Right chords are held back from the game; "PRESS AGAIN TO LOAD SLOT n" confirm (2 s; `PS1_STATE_CONFIRM=0` skips); the OSD moved to bottom centre.
- **Android touch controls** shrink into the side bars at 16:9 (checked on the title only).
- **Tests:** 1593 unit tests; regress 52/52 recomp and 52/52 interp (891 s, including fixture remakes).
  - In the agent's run, map-hold-triangle failed once at -j6 on interp and passed alone: a flake to watch.
- **Not live-tested:** the F7 confirm and chord masking.

## Merge, 2026-12-08 (35): save states
- **Controls:** F5 save / F6 slot / F7 load, 10 slots; pad Select+R1 / Select+Right / Select+L1. The display toggles moved to Ctrl+F5-F7.
- **Format:** compressed, with CRC + serial + build id checks. Design in `docs/notes/save-states.md`.
- **Recomp:** can load (switches to the interpreter) but not save.
- **Verified:** `PS1_STATE_VERIFY` byte-identical re-save after load in the field, battle mid-attack, COMMAND, title with XA, intro FMV, and a fresh session on both CPUs. `C:\tmp\savestates.png`.
- **Tests:** 1592 unit tests; regress 52/52 recomp and 52/52 interp (3 new state checkpoints).
- **Open:**
  - FMV: the frame right after a load looks like the pre-load frame (stale N× display after load?), to check.
  - Select+L1/R1 also reach the game.
  - No load confirmation.
  - The OSD/thumbnail covers the HP bar.
  - A CRC-valid but device-invalid file is caught only after RAM is overwritten.

## Merge, 2026-12-07 (34): sound accuracy pass
- **Tick timing:** SPU writes carry their tick's due time; the mixer plays them 12 ms late. First fight: squashed key-on gaps 261 → 18 (of ~1340); mean timing error 5.7 → 2.2 ms.
- **Live envelope reads (0x0C)** for the driver's voice stealing. Opening cutscene vs DuckStation: key-ons on a different voice 469 → 144 (of ~1470).
- **Sample end/loop handling** as SwanStation / psx-spx: the last block plays out; a loop address set mid-play is kept.
- **Tools and evidence:** `PS1_SPU_TRACE`, `tools/sfx_compare.py`, `docs/notes/sound-driver.md`. 1592 unit tests; regress 49/49 recomp and 49/49 interp.
- **Listening pack** `C:\tmp\sfx_compare\` (local only): cutscene before/after/reference with loudness-shape match 0.36→0.60, 0.75→0.85, 0.70→0.85, 0.93→0.96; fight and cellar before/after.
- **DuckStation's repo has an AGENTS.md asking AI tools not to work on it:** agents now run only the installed program and never read its source (references.md updated).

## Merge, 2026-12-07 (33): Android GLES 3.0 fallback presenter
- **Presenter:** `renderer_opengl.cpp` builds for GLES 3.0 too (`#version 300 es` filters). Vulkan stays the default; GLES is used when Vulkan fails, or forced with `PS1_PRESENTER=gles`.
- **First Boot / Settings on Android:** a welcome page replaces the window/full-screen page; the Display mode row is removed from Settings → Video.
- **Evidence:** `C:\tmp\android_gles.png`. GLES vs Vulkan: 2,963 of 2.59M pixels differ (Ashley's idle animation). The fallback with Vulkan blocked drew an identical title. 1578 unit tests; regress 49/49.
- **Untested:** GL context loss (never triggered on the emulator).
- **Seen:** at 16:9 the left touch d-pad slightly overlaps the wide picture's edge.

## Merge, 2026-12-07 (32): regress hardening
- **boot-to-new-game:** smoke.py crashed on a VRAM dump cut short at shutdown (no summary.txt, so the lit check failed). It now skips truncated dumps.
- **modern-chest-save-screen:** `PS1_DEBUG_CHEST` opened the chest mid-load at a fixed VBlank. It now waits for 30 idle field frames (reproduced 3/10 at -j10, now 12/12 at -j12).
- **State-keyed input:**
  - fixture loads use `wait:0x800F196C=1` instead of a timed Circle;
  - 18 menu walks press Down until the cursor `0x800F4E70` matches;
  - 16:9 map checks get wider press gaps.
- **regress.py:** each FAIL line states its first reason; retries report the first attempt's reason; fixtures are written atomically.
- **Evidence:** after the merge, recomp 49/49 (149 s) and `--cpu interp` 49/49 (141 s). The agent's runs: recomp 49/49 ×3, interp ×2, -j12 ×1.

## Merge, 2026-12-07 (31): Android milestone 2
- **`interp` APK flavour:** no game code (`tools/android.py check-no-game-code`: 4.2 MB .so, 0 recompiled symbols vs 4860 in the recomp flavour); defaults to the interpreter.
- **Emulator speed (interp):** 1.00x normal; 4x FF holds steady (choices 2/3/4x, default 4x); max 14.8x field, 17x battle.
- **Lifecycle and input:** pause in background with no catch-up sprint on return; touch overlay beside the 4:3 picture, hidden with a gamepad, with Settings toggle and opacity.
- **Disc page:** Android wording and pad/touch prompts; .cue via a folder grant.
- **Evidence:** `C:\tmp\android2.png`. 1577 unit tests; regress 47/49 in the parallel run.
  - modern-chest-save-screen hit 401 s (normally 20 s) and its reload follower failed with it. Both pass alone.
  - Second load-related flake today (boot-to-new-game on interp); investigate.
- **Left:** GLES presenter; First Boot Display page still shows F11/Alt+Enter wording on Android; real-device test.

## Merge, 2026-12-07 (30): interpreter increment 2
- **40:21 was sweep input timing:** `--advance-max` now defaults to 100000; interp arrives at VBlank 24917. Interp sweep: 355/360 rooms arrive, and the misses match recomp's.
- **past-the-dragon** now starts from the `opening` fixture with load-relative input, speed 12.
- **Differential test `PS1_DIFF=N`:** each callee runs sandboxed on interp vs recomp. 0 divergences in ~19.6k comparisons (Wine Cellar, first fight, boot → 40:21).
- **Speed:** RAM/scratchpad fast paths, `jr` link, inlined block executor. In game: Wine Cellar 310 → 333 fps, battle 329 → 359.
  - CPU-only (`tools/cpu_bench.py`): field 36x → 46x, battle 26x → 33x real time.
  - Drawing is 62-76% of game-thread time. Android estimate (SD 8 Gen 2): CPU ~21x field / ~15x battle vs the 4x target, so the renderer is the limit.
- **Tests:** 1577 unit tests; regress 49/49 recomp; `--cpu interp` 48/49.
  - The miss: boot-to-new-game failed once in the parallel run but passed 5/5 alone. A flake under load, to watch.

## Merge, 2026-12-07 (29): widescreen fog margins; 4:3 cutscenes (increment 9)
- **Snowfly seam:** the game paints a flat full-screen 2D backdrop and never clears the frame. Untextured / <4-texel full-4:3 layers now cover the wide margins; detailed pictures stay centred (no stretch). Fades darken the margins too.
- **Cutscenes:** `eventState>=2 && playMode==3 && scene byte 0x800EB9AF==1`, checked at BATTLE's frame swap (hook 0x8007629C, so the interpreter fires it too). Cut to 4:3 at once, back to wide after 3 frames. In-fight scripted moments stay wide.
  - **Note:** the cut lands as the HUD fades, a few frames before the camera leaves Ashley.
- **Evidence:** `C:\tmp\widescreen3.png`. 1571 unit tests; regress 49/49 (new `cutscene-16x9`).
- **Left:** the dragon cutscene at 16:9 unchecked; snowflake rects stay in the 4:3 area.

## Merges, 2026-12-07 (27-28): cached interpreter; widescreen culling
- **Cached interpreter** (`PS1_CPU=interp`, `[runtime] cpu`; default recomp).
  - Pre-decoded blocks with invalidation on stores, DMA and overlay loads; the same entry hooks by guest PC.
  - 1569 unit tests; regress 48/48 (recomp).
  - On interp: 47/48 (past-the-dragon misses its deadline at max speed; passes at PS1_SPEED=4). The sweep differs only at 40:21, which sits on a dialogue box (timing suspected, unproven).
  - **Speed (i9-14900K, 1x):** Wine Cellar 10.5x on interp vs 12.0x recomp; battle ~11x on both. About 100 guest MIPS in game; the game needs ~34 MIPS at 1x.
  - **Left:** the 40:21 cause, a differential test vs recomp, a cheaper per-store code-page check, branch-type flagged patches, Android device speed.
- **Widescreen culling (increment 8):** no patch needed.
  - The GTE squeeze means the game's own edge tests already cover the wide view; the dark margins are the edge of the loaded room. No pop-in while panning.
  - GP0 ~760/frame at 16:9 vs ~730 at 4:3; the 64 KB room packet buffer uses 10-15 KB.
  - The 16:9 checkpoint now checks that the left margin is filled. `C:\tmp\widescreen_cull.png`.
  - **Found:** the Snowfly Forest fog/DoF layer covers only the centre 4:3 (seam at 16:9). To fix next.

## Merge, 2026-12-07 (26): widescreen fixes; fast forward 2/3/4/8x
- **Full-screen menus pillarboxed:** detected by the menu id at 0x800F51C0; the GTE squeeze is off while one is open. No map ghosting.
- **COMMAND-redraw polygons stay 3D:** remembered by their packet address, so the field stays wide under the popup.
- **First-frame quirk fixed.**
- **Fast forward:** 2/3/4/8x, default 4x; Settings → Gameplay row; old values snap.
- **Battle sphere (on hold for the user's look):** w/h ~1.54 at 4:3 vs ~1.31-1.45 at 16:9. No code change.
- **Evidence:** `C:\tmp\widescreen2.png`. 1549 unit tests; regress 48/48; the 16:9 checkpoint now checks picture widths.

## Merge, 2026-12-07 (25): Android build, milestone 1
- **Toolchain:** SDK/NDK 28.2 in %LOCALAPPDATA%\Android\Sdk (~7.5 GB) plus the `it_x86_64` AVD (~6.5 GB).
- **Platform changes:** SDL 2.32.10 fetched into ignored `android/third_party/`; 64 MB game-thread stacks; the Vulkan surface is rebuilt after the picker/app switch.
- **Evidence:** emulator shots `C:\tmp\android.png`: picker page, First Boot, title, Wine Cellar at 60 VBlanks/s.
- **Desktop:** 1544 unit tests; regress 48/48.
- The APK contains the recompiled code: local only, never shared.

## Merge, 2026-12-07 (24): widescreen increments 6-7 (off by default)
- GTE vertex tagging (3D vs 2D; `PS1_TAG_OVERLAY=1`). Settings → Video "Aspect ratio" 4:3/16:9/16:10/21:9, applied on restart.
  - 3D is wider; edge-anchored HUD moves to the edges with the 4:3 padding; the title is pillarboxed; scale match 1.0 (no stretch).
  - Evidence: `C:\tmp\widescreen.png`. 1544 unit tests; regress 48/48 (new `map-field-button-16x9`); 4:3 output unchanged.
- **Open:**
  - The battle targeting sphere is partly squeezed: a never-stretch violation, to fix.
  - The map screen ghosts the HUD. The user decided full-screen menus are pillarboxed 4:3, which fixes it.
  - Some 16:9 field and COMMAND window shots appear 4:3; to check.
  - Edge pop-in until increment 8.

## Merges, 2026-12-07 (22-23): dispatch-target scan; faster tests and parallel regress
- **Dispatch targets** (`tools/dispatch_targets.py`, `docs/notes/dispatch-targets.md`): no other hand-built $ra target found. 22 real cross-function branch/`j` targets (shared epilogues/tails in BATTLE, MENU0, MENUF) now become entries generically in the recompiler.
  - gen_overlays.py splits only in reachable code; `-addr` drops a wrong start (BATTLE 0x800C2C10).
  - Room sweep `runs/room_sweep-20261207-151801`: zero dispatch misses.
- **Tests:**
  - Unit tests 19.6 s → 4.6 s (CD stall limit injectable, smaller verify/CDI images).
  - GOOL tests off via `PS1RECOMP_GOOL=OFF`; 1535 tests now.
  - `regress.py -j N` (default 6): 47/47 in 142 s, against about 11 min serial.
- Build/tests configure: `cmake -S ps1recomp -B build/tests -DPS1RECOMP_BUILD_TESTS=ON -DPS1RECOMP_GOOL=OFF`.

## Merge, 2026-12-07 (21): FMV pacing on guest time; CSO/CDI/PBP verified
- **FMV:** `cdSlice` runs on guest VBlanks instead of wall-clock µs. A timeout for unread sectors counts real time (reviewer must-fix).
  - TITLE.STR gap histogram: 4-VBlank gaps 55% → 77-80%; DuckStation 72%.
  - Runs `runs/20261207-133034-fmv-base` → `runs/20261207-140251-fmv-final`. `ds_ref.py --trace-mem` added.
- **Disc formats (verification only):** CSO v1/v2, CDI v3.5 and PBP each boot the Wine Cellar and verify good (`C:\tmp\formats.png`).
- 1649 unit tests; regress 47/47.

## Merge, 2026-12-07 (20): every-room sweep + Limestone Quarry fix
- **Sweep:** `runs/room_sweep-20261207-124356` (5 processes, 92 s).
  - 360 rooms: 355 arrived, 1 stuck (49:9), 1 skipped (32:24, no door leads in), 3 moved on by the game's own scenes.
  - Error census empty. Contact sheets in `C:\tmp\room_sweep\`.
- **Fix:** `BATTLE:0x800DC274` added to overlay_functions; 53:3 is clean.
- **Evidence:** regen; 1649 unit tests; regress 47/47.
  - The first full run was 45/47: the snowfly-forest fixture was stale. It was remade with `--make-fixtures` and the 4 forest checkpoints passed.
- **Next:** the user's playtest, with F12 / L3+R3 bug reports.

## Merges, 2026-12-07 (18-19): faster high-res rasterizer, bug reporter ready
- **Rasterizer (exact-span rows, stepped attributes):** ms per VBlank went 2x 5.7→2.6, 3x 10.0→5.4, 4x 14.0→8.4.
  - Output check: the gpu_replay hashes of 5864 4x frames are identical; the 4x screenshot differs in 0 pixels.
  - A worker-thread prototype was not merged (user: don't hyper-optimise).
- **Bug reporter:** summary, state and event rings, CD-read events, crash rings, hang watchdog.
  - Smoke report shows "zone 9 room 0 - Entrance to Darkness (Wine Cellar)".
- 1649 unit tests; regress 46/46.

## Merge, 2026-12-07 (17): host string table (English)
- All port-drawn text moved to `assets/lang/en.toml`: 193 ids across First Boot, Game files, Settings, debug menu, prompts, OSD and chest labels.
- `tools/check_strings.py` catches raw literals and missing or unused ids.
- Before/after: 26 headless shots identical (`C:\tmp\strings_en.png`). 1639 unit tests; regress 46/46.
- Note: the OSD font is upper-case only, so `osd.*` and `chest.*` values must stay upper case until the font grows.

## Merges, 2026-12-07 (15-16): Dithering two values, DISC folder
- **Dithering:** Original / High-res dither only. Old True gradient settings load as Original; F2/F9 are removed; the stills cache is at v2.
- **DISC folder:** `DISC/disc image goes here.txt`. Lookup order: CLI/env → DISC/ → saved path → config → sweep (depth 6, 2 s) → Game files page.
  - The boot EXE is read from the disc image.
  - Evidence: `C:\tmp\disc_folder.png`, which shows DISC/, the sweep, nothing found, and no extracted/ folder all reaching the Wine Cellar or the page.
- 1631 unit tests; regress 46/46.

## Merges, 2026-12-07 (12-14): presenters at N×, game files page, international plan
- **Hardware renderer increment 2:** the Vulkan and OpenGL windows show the 2x-4x picture with the same on-screen rectangle; Settings → Video gains Internal resolution (restart) and a three-way Dithering setting.
  - Cost of the high-res drawing per VBlank: 5.7 ms at 2x, 10.1 at 3x, 11.8 at 4x. Recommend 2x until the rasterizer gets faster.
  - Evidence: `C:\tmp\hwr_present.png`; 1607 tests; regress 46/46 (new `map-field-button-2x`).
  - User then dropped "True gradient": it looked flatter and lighter, and the dither is part of the art. Removal is next.
- **First Boot game files page:** a browser plus the Windows dialog; serial/length/last-sector check; path saved; returns if the disc goes missing; scripted runs fail fast.
  - Evidence: `C:\tmp\first_boot_disc.png`; 1624 tests; regress 46/46.
  - Next: the DISC folder, its readme, the install-tree sweep, and the EXE loaded from the disc.
- **International design:** `docs/notes/international.md`. About 265 hard-coded US addresses; the EU discs need LibCrypt and 50 Hz first. Questions parked above.

## Merges, 2026-12-07 (11): First Boot preview stills from the disc
- **Stills:** four, rendered from the disc in ~20 ms and cached in ignored game_assets. Nothing game-derived is in git.
- **Dither survey (GPU replay, share of pixels changed on vs off):** maxed Breakroom 43%, Room of Cheap Red Wine 43%, Cleansing Chantry 42%, Snowfly 28%.
- **Evidence:** `C:\tmp\first_boot_stills.png`; 1600 unit tests; regress 45/45.

## Merges, 2026-12-07 (10): hardware renderer design + first increment
- **Design:** hybrid renderer (1x VRAM authoritative plus an N× polygon display buffer). Widescreen squeezes the GTE screen X into a wider target; culling is widened by the margin.
- **Increment 1:** `PS1_INTERNAL_RES` (off by default). At 2x Ashley and the room are visibly sharper; the HUD and text stay 1x (`C:\tmp\hwr_first.png`).
- **Evidence:** 1596 unit tests; regress 45/45.
- **User decisions:** 4:3 cutscenes use a hard cut and apply only to cutscenes off the default camera.

## Merges, 2026-12-07 (9): framebuffer effects audit
- **Play-test reports:** both were already fixed on screen. A new pixel-count checkpoint guards them; it fails with the E6 fix reverted.
- **GPU audit:** all 4 blend modes, E6 set-only, dither, rare aligned fills, small VRAM copies and one texture window; three framebuffer-sourced effects. No mismatch with psx-spx.
- **Evidence:** `C:\tmp\fb_effects.png`; 1589 unit tests; regress 45/45.

## Merges, 2026-12-07 (8): debug fill inventory / max level
- **Fill inventory and max level** (debug Actions page, `PS1_DEBUG_ACTIONS`): the bag ends full and all arts, abilities and spells are learned. A save/reload keeps everything.
- **Quirks:**
  - Key/sigil flags persist in later saves.
  - The Status EQP column can read 1000, which crowds its neighbour.
- **Evidence:** `C:\tmp\debug_actions.png`; 1584 unit tests; regress 44/44.
- **Snowfly Forest map spacing merged** (user request: rooms too close, letters overlapping).
  - Room positions are spread ×1.73 through a MENU5 scaleRoomVertices hook; labels are now clear.
  - Side effect: outer rooms can sit under the compass and the room name.
  - **User decision:** leave it as is; the user will assess it in the forest during their playthrough.
  - Evidence: `C:\tmp\forest_map_spaced.png`; regress 44/44.

## Merges, 2026-12-07 (7): debug menu
- **Debug menu** (debug mode only): Cheats, Warp and Info pages; it pauses the game anywhere.
- **Run evidence:** the "strong" cheat → STR 999 on the Info page; the menu warp 9 → 40:0 in 161 VBlanks (`runs/20261207-051428-regress-debug-menu-warp`).
- **Evidence:** `C:\tmp\debug_menu.png`; 1578 unit tests; regress 42/42.

## Merges, 2026-12-07 (6): oversized polygons, fast forward closed
- **GPU:** oversized polygons (≥1024 wide / ≥512 tall) are dropped like on hardware; 6 tests; 1572 unit tests; regress 38/38.
- **Fast forward:** the old 8× sound-driver bug no longer reproduces (KON keeps firing at 8×, 16× and max). FMV fast forward works and audio resyncs.
  - New checkpoints sound-at-8x and sound-at-max (2/2).
  - The agent's fmv-fast-forward checkpoint was dropped: it plays the opening and depends on wall-clock time.

## Merges, 2026-12-07 (5): Snowfly Forest map
- **Feature:** exit letters and "?" on the forest MAP and minimap (Modern); Classic and other areas are unchanged.
- **Finding:** visited rooms were already all shown by the original.
- **Evidence:** `C:\tmp\forest_map.png` (4 rooms, A/B/C, eight ?s; minimap "C" plus three ?s); 1566 unit tests; regress 38/38.
- **Known limit:** reloading the current save keeps exits taken since then in memory.

## Merges, 2026-12-07 (4): debug warp, Snowfly Forest reachable
- **Warp:** Wine Cellar → Snowfly Forest 40:0 / 40:10 and Undercity West 48:0.
  - In 40:0 the MAP reads "Snowfly Forest / The Hunt Begins".
  - Forest exits come from the room door records (12 bytes: destination zone/room plus arrival tile; 2 tiles per exit).
  - Evidence: `C:\tmp\warp.png` (local).
- **Forest canopy: not a port bug.**
  - The field camera yaw carries over from the save (0xE00 from the wine-cellar save).
  - Room 40:0's per-tile canopy cull table only covers yaw ≈0x200, so at 0xE00 nothing is hidden. That is original behaviour; R1 turns the view and the game hides the canopy itself (`C:\tmp\forest_fix.png`).
  - Explained in `docs/notes/battle-room-render.md`.
  - Side find: the triangle rasterizer doesn't drop >1023x511 polygons (ROADMAP item added).
- **Evidence:** 1563 unit tests; regress 35/35.

## Merges, 2026-12-07 (3): Settings menu on the title screen
- **Settings menu:** △/F1 on the title opens it (four pages, all live, saved to settings.toml); the title pauses while it is open.
- **First Boot:** the page counter is fixed (curvature counts as part of the filter page, always 9).
- **Evidence:** `C:\tmp\settings_menu.png`; 1559 unit tests; regress 33/33.
- **Next:** Snowfly Forest needs a save (asked the user); otherwise the widescreen/hardware-renderer groundwork or HDR.

## Merges, 2026-12-07 (2): First Boot menu, map shortcut proven
- **First Boot menu:** settings file + shared menu toolkit + the First Boot menu (10 pages, original fallback look).
  - Checked by headless screenshots (18, contact sheet `C:\tmp\first_boot.png`).
  - Regress never sees it.
- **Map shortcut proven on screen:** from a new local `wine-cellar` fixture, hold △ opens the real MAP screen ("Wine Cellar / Entrance to Darkness") and ✕ returns to the field (`C:\tmp\map_shortcut.png`).
  - Test scripts gained `until:<addr>=<byte>`.
- **Evidence:** 1553 unit tests, regress 31/31.
- **Next:** Settings entry on the title screen (reusing the toolkit), the First Boot page-counter fix, then a route to a Snowfly Forest save.

## Merges, 2026-12-07: chest UI follow-ups, map shortcut
- **Save list:** the card label is removed (user decision). Save checkpoints 8/8.
- **Modern chest limits merged:** two halves, an amber half 2, a sidecar written when the card write completes, the "CHEST: NORMAL/EXPANDED" label and the SWITCH prompt. Regress 23/23.
- **Chest follow-ups** (`C:\tmp\chest_ui2.png`, local only):
  - The label sits in MENU's place.
  - L2/R2 paging works in all shared-list menus.
  - L1 works inside REMOVE lists.
  - New SAVE-screen save/reload checkpoints.
  - A BIOS event leak is fixed: closed events were never freed, so about the 4th card session of a run reported "MEMORY CARD is not inserted correctly".
- **Map shortcut:** hold △ 0.5 s, the touchpad or M. The only test save is in scene 0, where MAP is greyed out, so the map has not yet been seen opening.
- **Merges:** the entry_hooks/toml conflicts were resolved by union plus regen.
- **Evidence:** 1529 unit tests, regress 28/28.
- **Next:** a save where MAP is allowed (also needed for the forest map work), then the First Boot menu.

## Merges, night of 2026-12-06
- **Late merges** (regress 14/14 after each; 1522 tests):
  - **Scaling clean-up:** stretch removed; the window size follows the desktop scale.
  - **Swap confirm/cancel:** modern by default, swapped only during menu time; new `every-submenu-modern` checkpoint.
  - **Brightness/gamma:** in both renderers, on F8/F10.
  - **Saves:** measured as already fast (about 0.75 s save, 0.5 s load, via the HLE BIOS file calls). The save checkpoints are cut from about 40 s to about 11 s.
- **Instant storage chest:** merged (`vs_chest.cpp`).
  - **How the original works:** the container is the `containerData` block inside the current save. It is read from the card on open and kept only by a full SAVE on close.
  - **Instant mode** skips the prompt, the card screen and the save screens, and saves with the game's own packager. △ now commits as well (user decision).
  - **Merge fix:** the merge needed `regen.py`, because the new entry hook comes from `configs/entry_hooks.txt`; the first regress without it failed both chest checks.
  - **Regress:** the 10 other checkpoints passed, then instant-chest, instant-chest-triangle and classic-chest 3/3.
  - **Mockup:** extended-slot tint options at `runs/mockups/chest_extended_tint.png` (local). The user chose amber.
- **Battle-effect plugins:** all 119 non-empty PLG effects are compiled (67 images + EFFPURGE).
  - **Dispatch:** a discriminator word picks between identical-looking plugins.
  - **Jump tables:** detection now covers a base register set once inside a loop with no calls.
  - **Forced through `PS1_DEBUG_EFFECTS`:** 119/119 started and 92 finished cleanly; 27 stayed in state 4 under the test driver (listed in ROADMAP).
  - **Checks:** 228 recompiler tests and 1512 runtime tests passed.
- **Stairs "freeze" after the dragon:** not a runtime bug. The Lea Monde title card waits for a button press, and the checkpoint's presses had run out.
  - **Fix:** presses now last the whole window, and `PS1_CD_TRACE=<n>` sets the trace cap.
  - **Result:** 6/6 from boot and 20/20 from the save reached the Wine Cellar.
- **Memory-card round trips:** new checkpoints save-overwrite(+reload) and save-slot2(+reload).
  - **regress.py:** `from_card`, `card_saved`, and per-checkpoint `load` scripts. smoke.py gains `--card2`.
  - **Regress: 10/10 passed.** The saves run for the full 40 s; a faster-saves item is on the ROADMAP.
- **User decisions:**
  - no default screen filter (chosen in First Boot);
  - the title fills the frame like gameplay, as on a real TV, which answers display question (1);
  - one 50-slot save list across 10 cards, with an S# card label;
  - fast saves and loads;
  - instant storage chest, Classic/Modern limits and tinted extended slots.

## 2026-12-06: Loop 24, sound accuracy pass (user request: SFX glitch)

- **SPU envelope and volume fixes** (psx-spx "SPU Envelope Operation"). The old ADSR had three bugs:
  - Decay read the sustain level from the wrong half of the register (ADSR2 bits 0-3 instead of ADSR1 bits 0-3).
  - Release read its rate from bits 4-8 instead of 0-4.
  - Slow rates had no rate counter: any shift above 11 became 1 step per sample, so slow attacks, sustains and releases ran up to hundreds of times too fast.
  - One `envelopeTick` now drives ADSR and the volume sweeps.
  - Voice and main volumes are "register × 2" in fixed mode. Sweep mode (bit 15) runs the envelope; it used to be mixed as a negative volume.
  - Output level is now about 4× what it was. During the intro's music the mix peaks 1–4% over full scale (clip-dump probe: 32836–34092 against 32767). The voices all have plausible game volumes, and the hardware also clamps at that point.
  - Tests: 6 new and 3 corrected; 1310/1310 runtime tests pass.
- **Measurement:**
  - `PS1_SPU_STATS` now also counts key-ons re-latched before the mixer drained them, start-address writes under a latched key-on, and key-offs under a latched key-on. In the first fight they are 0 in almost every second, 1–3 in a few. The once-per-callback key-on drain is not the main problem.
  - `PS1_WAV=<path>` records the mixer output to a WAV file.
  - Runs: `runs/20261206-094618-sfx-measure`, `runs/20261206-095604-sfx-env`.
- **Gaussian interpolation:**
  - Voices go through the hardware's 4-tap filter, using the 512-entry table from psx-spx (each set of four taps sums to 7F7Fh–7F81h, checked on import). Before, they stepped from sample to sample.
  - The history carries across ADPCM blocks. A key-on starts from silence.
  - Pitch is capped at 4000h, as on hardware.
  - Measured on the fight scene: the high-frequency share (difference energy / energy) falls from 0.295 to 0.168 at the same RMS (`runs/20261206-100857-sfx-gauss`). That is the stepping noise gone.
- **Reverb:**
  - Implemented from the psx-spx formula: same-side and cross reflections, four combs and two all-pass filters, run at 22.05 kHz over the ring buffer in sound RAM, with the documented 39-tap filter on input and output.
  - Only reverb-enabled voices (EON) feed it. Its output joins the mix before the main volume. SPUCNT bit 7 gates writes to the buffer.
  - VS uses it everywhere: ESA EA44h, EVOL 4A00h–4E00h, vIIR 6000h, most music voices routed in.
  - In game the level stays stable (RMS 3086 vs 3259 without reverb), and near-silent samples drop from 5.0% to 4.1% as the tails fill the gaps (`runs/20261206-101904-sfx-reverb`).
- **Noise generator** rewritten to the documented algorithm. The old one was a 15-bit right-shift register that never went negative and ignored the noise-frequency shift.
- Tests: 1315 pass; new ones cover reverb wiring and gating, and noise sign and frequency. `PS1_SPU_STATS` also prints EVOL, ESA, EON and vIIR.
- **Register writes replay in order, in time:**
  - **Before:** voice settings applied at write time on the game thread, while KON/KOFF were latched until the next ~23 ms audio callback, so a reused voice briefly played its old sound with the new pitch or loop point. Short notes were lost, because both bits were drained at once and "key-on wins" was the workaround.
  - **Now:** voice registers, KON/KOFF and PMON/NON/EON are queued with a timestamp. The SDL mixer replays them in order, each at its share of the time since the last mix. Lockstep and the tests replay them before sample 0.
  - Readback comes from what the game wrote. A queued KON clears ENDX and hides it until replayed.
  - A KOFF within one 240 Hz driver tick (183 samples) of its KON is held back to that tick. Writes from several ticks can reach one mix together (a catch-up after a stall, fast forward, lockstep), and a one-tick note must still sound. A new KON cancels the held-back KOFF.
  - Reviewer pass: two should-fix findings (bunched ticks silencing notes; ENDX re-set before a queued KON lands), both fixed with tests. Nits fixed as well: O(1) readback of 0Ch/0Eh, the dead latches removed, `reset()` now locks.
  - **Evidence:** queue depth at most ~550 writes per mix. Notes keyed off within 64 samples happen only under fast forward and at boot (all voices keyed off for initialisation), never at 1× (`runs/20261206-104105-sfx-queue`). Tests 1318 pass; `regress.py` 5/5 including past-the-wyvern.
- **Framebuffer effects started (user's next priority):** both known cases are already fixed. The logos are separate screens with fades (`runs/20261206-110404-logos`), and the balloons were fixed in Loop 15. The ROADMAP item now starts with a GP0 feature audit.
- **GPU feature audit, first pass:** GP0 packets from 85 frames of the opening and the first fight (`runs/20261206-110741-fx-audit`).
  - VS uses:
    - 4356 subtractive (B−F) Gouraud triangles;
    - B+F/4 and average lines;
    - semi-transparent textured quads in all four modes;
    - the dither bit on almost every frame;
    - 249 VRAM-to-VRAM copies;
    - E6 set-mask in 3 frames;
    - texture windows in 12 frames.
  - Fixed, per psx-spx:
    - **Dither** is added to the 8-bit colour before truncation. Before, it ran on the truncated 15-bit value and could only darken half the pixels. It is now limited to Gouraud and texture-modulated primitives; flat polygons, rectangles and raw textures used to be dithered too.
    - **Blending** keeps the foreground's bit 15, not the background's.
    - **Raw-texture Gouraud polygons** blend when STP is set; they used to be written opaque.
    - **GP0(E6) mask bits** are implemented: force bit 15, and don't draw over masked pixels, for primitives and both copy commands, mirrored in GPUSTAT 11–12. They were ignored before.
  - Reviewer: ship. Two nits fixed (single-point Gouraud lines are now dithered; env values that don't parse fall back to the default). Not done: save states don't restore E1/E6 state, an older gap.
  - Tests: 1321 pass.
- **User play test (2026-12-06), first notes:** "pretty good so far".
  - Map screen leaves tracers, and the minimap shows only its border (both logged in the framebuffer item; the E6 mask fix may be related).
  - SFX sound too slow or reverb too long (logged in the sound item).
  - The intro movie may have had no sound (STR/XA item).
  - The window is too small, and the volume is too loud.
- **Display scaling decided (user):** the default is pure integer scaling, with non-integer scaling as a Video-menu option (ROADMAP "Display modes for every device").
- **Regression check made robust:** `boot-to-new-game` failed once because its very last shot landed on a cutscene fade to black (`runs/20261206-113240-...`). The passing run fades at VBlanks 1206, 6601 and 9900 too. `regress.py` now accepts a lit frame among the last three.
- **Merges, evening of 2026-12-06** (each verified by build, unit tests and regress before pushing):
  - **Save-fixture checkpoints:**
    - The regress fixture `game_assets/test_fixtures/opening.mcd` (ignored) is made automatically.
    - 4 checkpoints start from it via CONTINUE (○ confirms on the load screens).
  - **Early stop:**
    - smoke `--stop-when` ends a run once the expects match.
    - The full suite now takes ~2.5 min (was ~14).
    - `PS1_INPUT_SCRIPT=@file` supports long scripts.
  - **Disc formats:**
    - **CSO v1/v2 (deflate):** v2 with LZ4 is refused with a clear message.
    - **CDI v2/v3/v3.5:** single-session only; tested against self-made images only, no real DiscJuggler file yet.
    - **MDS:** dropped from the in-game checks (user).
  - **Bug reports:**
    - F12 / L3+R3 writes `bug_reports/<time>/`, ~6 MB, containing: 30 s of pictures, inputs since boot, RAM/VRAM/SPU, cards, settings and the log tail.
    - The user approved F12, L3+R3, filling in the note afterwards and always-on recording in memory.
  - **Logging:**
    - **Capture:** stdout/stderr go into a 50 MB RAM ring. It is written once as `last_played.log` (+ `.prev`) on quit, close or crash, and each crash also keeps `crashes/crash_<YYYYMMDD-HHMMSS>.log`.
    - **Levels:** trace, debug, info (the default), warn and error, set with `PS1_LOG_LEVEL` / `--log-level` and per-tag overrides; smoke uses `debug,frame=trace`.
    - **Volume:** normal logs run ~20 KB/min. A test crash (`PS1_TEST_CRASH=300:segv`) wrote both files.
  - **Intermittent hang:** past-the-dragon stalls in ~1 of 3 runs, from NEW GAME too (CD reads stop near LBA 120254). Investigation running (user OK'd).
- **Merges, afternoon of 2026-12-06** (all verified by build + unit tests + regress before pushing):
  - **MDEC review fixes** (15bpp rounds `min((c+4)>>3,31)`, 9-bit wrap+saturate on both paths, atomic decode counter, truncated block → no pixels, `dataInFull` always false).
    - Frame pacing vs DuckStation, 560 decodes: DS has 71% 4-VBlank gaps and none of 2; ours has 48–62% 4-gaps, a few 2-gaps, and varies run to run. Likely CD sector delivery tied to host ticks; follow-up in the MDEC item.
  - **Controller icons review fixes:** CLUT recoloured only while the icon page is present; inline glyphs use a fixed `palettes.text` ramp; STP bit kept; parse checks.
  - **True colour review fixes + accuracy fix:**
    - flat-textured polys modulate with the full 8-bit colour (accuracy fix on the default path, as on hardware; brightens some textures by 1–2 steps);
    - GPU recordings carry a `PS1GPUREC1` header that the guard blocks.
  - **Disc images:** BIN/CUE, CHD, ECM, CCD, MDS, PBP; redump verification; hardened against crafted headers; VirtualFs locked.
    - The user's BIN verifies as USA (eb695a2e).
  - **Code-pointer function discovery** (recompiler):
    - 15 BATTLE functions/blocks reached only through pointer tables (0x800F1760, 0x800F1790) are now real entries; 0 elsewhere.
    - Removes the `0x800E3FF4` dispatch miss on the past-the-dragon route.
    - 218 recompiler tests; regress 6/6, no `[DISPATCH] Unknown target` in any run.
  - **Tools:**
    - regress builds once and stops if the build fails (a locked exe made it test a stale build);
    - smoke moves a locked exe aside and relinks;
    - test windows open in the left third of the screen (`PS1_WINDOW_PLACE=left-third`, user request).
  - **Map checks:**
    - **Minimap rooms confirmed** in the Wine Cellar (`runs/20261206-161712-map-trails6/shots/disp_147030.png`).
    - **Map-screen trails still unverified:** 6 scripted runs never reached the map (timing varies; △ in battle mode opens the quick-item ring).
    - Needs the save-fixture work (in progress) plus a `wait:` on the menu id at 0x800F51C0 (0x46 = map). Then add a map regress checkpoint that rotates and scrolls.
- **Post-dragon hang fixed: recompiler jump tables** (parallel agent, `worktree-agent-a021e0cd986e35dcc`, merged).
  - **Cause:** BATTLE `func_800AC168` (a per-colour fade) forms its switch-table pointer before a loop, 13 instructions before the `jr`. The detector looked back only 12, so the case labels 0x800AC1D0/0x800AC344 went to runtime dispatch, the fade never ran, and the scene never advanced.
    - `detectJumpTable` now accepts a pointer register written exactly once, with a bound check and the first entry inside the function. 6 unit tests.
  - **Minimap fixed:**
    - HLE ResetGraph left libgpu's VRAM size at 0x80033448 at 0, so `SetDrawArea` clamped the minimap's area to one pixel.
    - `gpu_env_addr = 0x80033444` in configs/vagrant_story.toml fixes it: the room shows in the Wine Cellar (`runs/20261206-143400-cellar-minimap2` in that worktree).
    - Other SetDrawArea users were probably affected too.
  - **Map screen:** one frame showed no trails; not exercised further.
  - **New regress checkpoint `past-the-dragon`:** cheats `invincible` + `strong`, reaches ZONE009 (target 2846). On main after regen: 1400 + 194 tests pass.
    - 5/6 pass. past-the-dragon reaches the cellar but logs `[DISPATCH] Unknown target: 0x800E3FF4` (RA 0x800E389C): a `jalr` through the BATTLE function-pointer table at 0x800F1760 into a function the recompiler never found (`runs/20261206-150608-regress-past-the-dragon`). Being fixed next.
  - **Quick Manual:** content pages render blank and □ doesn't turn the page (found by the prompts agent, `runs/20261206-142039-qm-off`). Not chased yet.
- **Intro movie sound fixed: XA-ADPCM audio merged** (parallel agent, `worktree-agent-a64e6c10c427102f4`). See the ROADMAP XA item. On main: 1400 tests and regress 5/5.
- **Display modes merged** (parallel agent, `worktree-agent-a2991cf648cffd2a1`): borderless full screen with integer scaling by default (see ROADMAP "Display modes"). Window captures: `runs/20261206-133606-fix-win` in that worktree. On main: 1376 tests and regress 5/5.
- **Map tracers and minimap (parallel agent, `worktree-agent-a418a044fb0d9b001`).** Neither screen could be reached in a test run, so no GPU change was made.
  - **Map tracers, likely fixed by bea34a9** (from rood-reverse code):
    - MENU5 sets GP0(E6h)=1 before `darkenBackground` copies the previous frame back with raw semi-transparent sprites. Only bit-15 texels blend, and the mask bit is what sets them.
    - With E6 ignored (before bea34a9) the copy was opaque, so old map lines never faded: the user's tracers.
    - Two new tests model the sequence: with the mask bit a line fades 31→16→8→…→1, without it the line stays.
  - **Minimap border only: not explained.** It only draws its rooms when room data 0x800F1BF8 == 0x101, `simpleMap` bit 0 is set and the map pointer 0x800F1C94 is non-null. In every prologue room the pointer is null, so only the border shows there, which may be correct.
    - Needs a GP0 capture in a room with a map (after the dragon).
  - **Blocker found: the game hangs after the dragon's death cutscene** (beaten with local cheats).
    - The camera shot of the floor's underside keeps rendering, but the Wine Cellar never loads. The last CD commands are Setloc 75100, ReadN, Getstat, Pause.
    - Runs: `runs/20261206-131636-mm-hang` etc. in that worktree.
    - Being investigated next.
- **SFX "too slow / reverb too long" fixed: the sound driver ran at 45% tempo** (parallel agent, `worktree-agent-a28c9c4a70dc00c64`, merged).
  - **Cause:** VS's driver runs on a 240 Hz root-counter-2 callback. Our game-thread pump fired several due ticks in one loop, and they merged into one, so 55% were lost (counter 0x8002F54C advanced ~110/s).
  - **Fix:** ticks queue (cap 8) and all run. Ticks that arrive while the event is disabled are held and run after EnableEvent (reviewer fix).
  - **Evidence:** DuckStation's audio was recorded with a per-process loopback recorder (scratchpad `proccap`) over the same 36 s of the opening cutscene.
    - Before → after, loudness-envelope correlation: 0.590 → 0.969.
    - Before → after, mean level difference: 4.88 → 1.05 dB.
    - Pitch was always right (441 Hz in both); sequence events used to come about 2× late.
    - Our SPU reverb and envelopes already matched.
  - **Music is now faster too:** earlier "music sounds right" impressions were at 45% tempo.
  - **On main:** 1353 tests, regress 5/5.
  - **Left:**
    - ticks still arrive in bursts of ~2 (up to ~8 ms jitter);
    - the SPUCNT mute bit, pitch-modulation source and clamp order differ slightly from DuckStation;
    - no sound for the logo or intro movie.
- **Screen filters, CRT curvature and video-signal emulation merged** (parallel agent, `worktree-agent-a0e83025b99a29e2e`): see the ROADMAP "Screen filters" item. On main: 1350 tests and regress 5/5 (`runs/20261206-1240..-124445`).
- **Memory card save and load work in game** (parallel agent, `worktree-agent-a74182a3d780b80f9`, merged):
  - **Why saves failed:** VS's own firstfile looks up the "bu" device in the kernel device table (RAM 0x150/0x154), which our HLE BIOS never built, so the game saw no saves.
    - Its async open (8001h/8002h) waits for a card "done" event that was never fired.
    - B(44h) rename was missing; the save renames VAG1 → VAGA → VAG1.
  - **Reviewer fixes:**
    - failed async transfers report "no card" (100h) or an error (8000h);
    - card files are written to `.tmp` and then renamed;
    - a short or unusable file is kept as `.bak`, not half-loaded.
  - **Test-only patch:** `PS1_FLAGS=saveanywhere`.
  - **Smoke cards:** each smoke run gets fresh cards (`PS1_MEMCARD_DIR`). Once a save exists, the title highlights CONTINUE, as the original does.
  - **Evidence:**
    - Save in the first fight: `runs/20261206-121110-mc-save3`. `card1.mcd` holds BASLUS-01040VAG1 in 3 blocks.
    - Load after a fresh boot: `runs/20261206-121256-mc-load3`. disp_01653 shows "Game loaded.", and disp_03000 is back in the fight.
  - **On main:** regen + 1333 tests + regress 5/5 (`runs/20261206-123403-...`).
  - **Untested:** a real save point, slot 2, overwriting a save.
- **Fast loading merged** (parallel agent, `worktree-agent-aa5c0bffcbd38d36c`, 7109069 + 9eedd0a): see the ROADMAP fast-loading item. At 1×, boot load 0.64 → 0.33 s and New Game 2.98 → 2.16 s. The reviewer's fixes are in. On main: 1326 tests and regress 5/5 (`runs/20261206-1219..-122352`). `regress.py` now accepts a lit frame among the last five shots: the opening's dim "Background Supervisors" credit card also reads as black.
- **Window and volume:**
  - `PS1_WINDOW_SCALE` defaults to 2× the 800×600 window (1600×1200; user asked for 2× after first trying 3×), clamped to 90% of the desktop at 4:3. `smoke.py` (and so `regress.py`) keeps 1×.
  - `PS1_VOLUME` (0..1, default 0.5) scales the output after the mixer. The faithful SPU level is kept in `PS1_WAV` captures.
- Analysis venv (numpy and Pillow) on the native Windows Python 3.13 (`py -3.13 -m venv`). MSYS's Python is PEP 668-managed and has no Pillow wheels.

## 2026-12-06: Loop 23, past the wyvern (two recompiler return bugs)
- **Winning the first fight** with ○ repeated every 20 VBlanks works. But the game then sat on the "Visual Effects Supervisor" credit card forever (`runs/20261206-075258-fight-win2`). The game loop was alive, VRAM never changed again, and the last CD read was ZONE004.ZND. The same happens at 4x (`runs/20261206-080320-credits-4x`), so it isn't the 8x sound-driver issue.
- **Bug 1, dispatch miss 0x800E7540.** BATTLE `func_800E678C` copies `$ra` into `$t8` and returns with `jr $t8`. That was emitted as a dispatch to a mid-caller address.
  - Fix: in a function that copies `$ra` into a register (`addu/or rx, ra, zero`), `jr rx` equal to the entry `$ra` is a return. Narrowed to those registers after review, so other odd jumps still fail loudly: 2 sites in VS.
- **Bug 2, the real hang** (found by mips-analyst). `func_800E7454` sets `$ra` = 0x800DB890 (a shared epilogue) and runs into the split-off `jr $ra` at 0x800E75CC.
  - The fall-through call just returned, so the epilogue never ran: 48 bytes of stack leaked and `s0/s1/s2/s5` were left wrong.
  - `func_8008A364`'s actor-teardown loop (`for i=2..15`, counter in `s0`) then ran about 2^31 times.
  - Fix: the fall-through gets the same `$ra` resume checks the out-of-range labels already had (156 sites).
- **Evidence:** `runs/20261206-081719-after-wyvern`. After the card the game reads STAFF006.GIM, ZONE005.ZND, MAP005.MPD, models and sound effects, and plays the next cutscene (Sydney/Hardin, "Does the damned thing even exist?" at disp_35701). It waits there for a button. 0 dispatch misses.
- **Regression suite:**
  - New checkpoint past-the-wyvern (MAP005.MPD must be read; ○ repeats for the whole run).
  - Per-checkpoint `allow` regexes, for the repeater's intended timeout.
  - The 0x800E7540 exemption is gone.
  - L2 checkpoint now retries the press (a fixed-time press missed once).
  - 5/5 pass (`runs/20261206-0827..0840-regress-*`).
- **Tests:** 4 new recompiler tests. `HijackedReturnAddress.OrdinaryIndirectJumpStillReturns` had been failing on main. It predated `detectExternalReturnTargets`: `$ra = X; jr $s4` must resume at X. It is rewritten as `RaPointingElsewhereResumesThereAfterTheJump`. ps1Recomp_tests: 194/194.
- **Reviews:** two reviewer passes, both "ship". The first narrowed the `$ra`-copy check. The second found that only 0x800E7454 has a live fall-through among the 9 functions with the new form.
- **Further in (Loop 23):** with ○ repeated for the whole run, the game plays through the Sydney/Hardin cutscene into the dragon fight, in battle mode with the HUD (`runs/20261206-090809-next-room`, disp_72000).
  - ○ alone loses that fight, and the Game Over screen (Continue / Title) renders correctly (disp_121501). Continue restarts the fight.
  - No screen on this path draws the button-icon cells (`PS1_TEX_WATCH`, `runs/20261206-091319-icon-hunt`), so tutorial and save-screen prompts need debug warps first.
- **Fast-forward icon (user request, 2026-12-06).**
  - `runtime/gpu/osd.h`: host-drawn indicators painted into the composed display image before upload (Vulkan and OpenGL) and into the `disp_*` dumps, never into VRAM.
  - Fast forward shows a light ">>" with a dark outline in the top-right. The glyph is 15x13 at 320x240 and scales 2x per axis in 512/640-wide and 480-line modes.
  - `ff` in `PS1_INPUT_SCRIPT` holds the host's fast forward, so a script can now test it, including the mute setting.
  - Evidence: `runs/20261206-094037-ff-icon`. The title (512x448) shows the icon at disp_01500, during `1100:ff/600`, and not at disp_01800. 5 new unit tests (4 OSD, 1 script).
- **First person moved to L3 (user decision, 2026-12-06).**
  - Vagrant Story's config now has `[input.controls.controller]`: `leftstick = "r3"` (the L3 click sends the game its R3, its first-person view) and `rightstick = "none"`.
  - The runtime loads a game's `[input.controls]` as defaults under the player's controls.toml.
  - A fast-forward button with no game binding now engages the moment it goes down, with no ¼ s tap window.
  - A run logs `[input] game defaults: 2 changes` (`runs/20261206-093741-l3-first-person`). Not tried on a real pad here: none is connected.
- **Debug cheats (Loop 23):** debug mode (`--debug` / `PS1_DEBUG=1`) plus `[[debug.cheats]]` in the game TOML: pointer chain, offset, size, and a constant or a copied field. They are applied every VBlank, switched on with `PS1_CHEATS`.
  - Ashley's stats come from RAM dumps (`runs/20261206-091807-ram-hp`) and are confirmed through `vs_battle_actors[0]`→`stats`. HP is at 0x8011FA58 in every dump.
  - `invincible` holds HP 250/250 through the dragon fight with no Game Over (`runs/20261206-092353-invincible`, disp_93000).
  - 4 unit tests; regress first-fight-menu and past-the-wyvern pass.

## 2026-12-05: Loop 17, black cutscene rooms fixed (recompiler delay-slot bug)
- **Ground truth from DuckStation:** `tools/ds_ref.py` (new) runs the user's DuckStation on the user's disc, enables its GDB server for the run only (settings.ini backed up and restored), and either dumps main RAM + scratchpad every N seconds once a condition holds, or records register/GTE state at breakpoints (`--trace-at`). Our runtime gets the matching dump, `PS1_RAM_EVERY=<n>` (RAM + scratchpad every n VBlanks into the shot dir). Dumps are game data and stay in `runs/`.
- **What the comparison showed** (`runs/ds-cutscene` vs `runs/20261205-215105-ours-cutscene`): same location (0x14), same geometry section, identical object matrices, view matrices and camera on every matching shot, and for the same polygons identical GTE inputs and screen positions (`PS1_ROOM_TRACE`, new). But DuckStation wrote ~227 textured room polygons a frame and we wrote 40. A per-stage count (`runs/ds-trace2`, `PS1_ROOM_OBJTRACE`, new) found it: DuckStation runs all 40 room objects through the emitter, we ran 20, with the remaining-objects counter `s2` falling by 2 per object.
- **Cause:** at 0x80097344 the loop calls the emitter with `jal`, and its delay slot `addiu s2, s2, -1` is also the target of the loop's skip branches. The recompiler re-emits such a delay slot under its label for the branches, but only guarded the fall-through for conditional branches, so after a `jal`/`jalr` returned the slot ran again. Fixed in `instruction_emitter.cpp` (114 sites in the game have this shape). The room-diag hooks are off again in `configs/entry_hooks.txt`.
- **Evidence:** `runs/20261205-220735-room-fix`: the briefing room (table, papers, lamp, chairs, windows) at disp_06601/09360, the Duke's chair and window at disp_13680, the VKP Headquarters city at disp_06122; census clean, 0 dispatch misses.
- **Reviewer pass:** the JAL/JALR guard is right. It also found a neighbour in the same path: after a `jr` whose delay slot is a branch target, the following code was emitted as data (BATTLE 0x800D990C, 0x800DB4C0, 0x800DC380), so a branch to that slot ran one instruction and skipped ahead. Fixed too; the three sites now decode as code. Regression `runs/20261205-221157-regress-dsfix`: census clean, cutscene rooms drawn. (Open nit from the review: BLTZAL/BGEZAL are emitted as in-function gotos, so a `jr ra` in their target would return from the whole host function; 4 sites, not checked.)
- **Intermittent opening-load hang fixed.** Reproduced with 4 concurrent 4x runs (`hang-a3`, `hang-d1`: 2 of 20). Stall samples showed the BATTLE main loop alive (`func_8007629C` = frame flip, `func_8004261C` = `vs_main_gametimeUpdate`); `PS1_CD_TRACE` showed the hung run sending no CD command after a GetStat where the good one starts the next read. The mips-analyst read the dumps (`PS1_RAM_EVERY`): game queue slot stuck at Reading, `disk.state` 2, libds at {2, 0xB} with timeout 0 and `dsSystem.paramPtr` NULL for a Setloc. An interrupt burst at yields inside `parcpy`, while `_DsPacket2` was filling in a queue entry, dispatched the entry before its parameter pointer was written; `CD_cw` refused it and libds has no retry. On hardware the window is microseconds. Fix: new recompiler config `[[pump_only]]` (`configs/pump_only.txt`): listed backward branches yield with `Bios::pumpOnly` (clock runs, nothing dispatched); `parcpy`'s loop is the one entry. Reviewer pass (ship; nits applied; the enqueue loops' own back-edges noted as a possible follow-up). After: 16 of 16 runs through the opening, census clean (`runs/20261205-2244*-fix-*`). Notes: `docs/notes/cd-loader.md`.
- **New Game reaches player control.** `--input "1100:start,1300:cross"` alone sits on "Have you found Sydney?" from VBlank ~27900 (`runs/20261205-225251-newgame-long`): story dialogue waits for X, unlike the attract demo. With `PS1_AUTO_CROSS=240` the opening plays through (full rooms, balloons) and the HUD (HP 250/250, MP 50/50, RISK ZERO, body status) is up by VBlank ~18000 (`runs/20261205-225705-newgame-cross`). Left held from 19000 walks Ashley to the cart at the upper left and the camera follows (`runs/20261205-230151-newgame-move`, disp_18960 vs disp_19620). ROADMAP item ticked; census clean in all three runs.
- **Runtime tests on Windows:** `ps1Runtime_tests` built but died mid-suite (a test's `ps1::Memory` on the 1 MB stack) and four CD tests encoded the pre-Loop 16 drive. Now 1211 of 1235 pass; the rest (21 temp-file deletes Windows refuses, 2 GPU HLE mismatches) are a ROADMAP item.
- **Controller support, first piece:** the sticky prompt-device policy (`ActiveDeviceTracker`), with 14 unit tests, wired into the SDL loop (logs changes; no on-screen prompts yet). Controller connect logs its layout family. Regression `runs/*-prompts`: census clean.
- **Controller, second piece:** right stick → L1/R1 camera rotation (d-pad in first person, flag still unverified: 0x800F186C stayed 0 after Select). **R3 held = fast forward** (user request), alongside Tab. 61 input tests pass; regression `runs/*-r3-ff` census clean.
- **First person = R3 (Loop 18).** Found from BATTLE's camera-mode switch, then probed: an R3 tap enters first person (flags at 0x800F186C/0x800F19C8 go to 1, camera drops to eye level, `runs/20261206-000251-fp-probe2`); L3/L2/R2/Select/Triangle don't. The flag in `configs/vagrant_story.toml` was right. Since the user's fast-forward default is also R3, R3 is now tap = game R3, hold ≥250 ms = fast forward. The smoke input script gained `l2`, `r2`, `l3`, `r3`. Regression `runs/*-r3-tap` census clean.
- **Rebindable controls (Loop 18):** `Bindings` replaces the hard-coded tables in the event loop: `controls.toml` next to the exe (template `configs/controls.example.toml`) rebinds keys and pad buttons, moves or removes fast forward, and has `nintendo_swap`; Nintendo pads are now read by position. Run `runs/*-controls` with the template plus two bad lines: "34 changes", both errors printed, census clean. Full runtime suite: 1242 pass, failures only the known Windows/GPU baseline.
- **Button icon set (Loop 18):** `tools/make_button_icons.py` generates 112 original icons in 5 families into `assets/icons/` (atlases, 4x versions, `icons.toml` index, MANIFEST entries); no third-party or game art, no dependencies, deterministic. Checked the 4x contact sheet and the native atlases zoomed: menu lines and stick labels re-tuned after the first look; inline 12x9 still soft.
- **Icon VRAM rects verified (Loop 18):** new `PS1_VRAM_EVERY=<n>` writes raw VRAM (keeps bit 15, which 4-bit pages need; the PPM dumps lose it). Decoding the font page from `runs/20261206-011937-vram-icons` confirms the reference port's rects and adds the order: face icons triangle/square/circle/cross at texel (0..48,128) 16x16, L1/R1/L2/R2 at (0..48,145) 16x12, inline glyphs at (328..364,98) 12x9, CLUT (944,223). All hash identically from VBlank 1500 to 34500. Details in docs/notes/button-icons.md.
- **In-game icon swap (Loop 18):** `IconSwap` repaints the game's 12 button-icon slots (4 face, 4 shoulder, 4 inline) with our icons for the active device, quantised to the font CLUT and chosen through the player's bindings. Verified from VRAM (`runs/20261206-*-icons-xbox2`: Y/X/B/A and LB/RB/LT/RT in the game's slots; "[icons] repainted 12 slots (xbox)"). The native atlases are now stored-zlib PNGs, so the runtime decodes them without a zlib.
- **Found: opening the menu stops the game.** Triangle in the first area → `[DISPATCH] Unknown target: 0x8001A15C` and VBlanks stop (`runs/20261206-015119-icons-menu`).
  - **Cause 1, fixed:** 0x8001A15C is a case of the sound driver's opcode reader `Sound_PeekNextOpcode` (0x80019FC4), the last entry (opcode 31) of its second switch table (26 entries at 0x800100EC). The table base `t0` is set in the prologue, 58 instructions before the `jr`, past the detector's 40-instruction trace, so that `jr` fell back to the dispatcher. The single-write base fallback now also covers temporaries in functions that make no calls. Regenerated output differs only in this function (switch tables 83 → 84); the miss is gone (`runs/20261206-015553-icons-menu2`).
  - **Cause 2, fixed: a guest stack leak in every BATTLE frame.** The game thread spun in the boot allocator `func_80043E3C` because the heap's top free block (0x801F4D00) held stack frames: saved return addresses written by the sound driver and BATTLE (`PS1_WRITE_LOG` + new `PS1_WRITE_LOG_FROM`). The new `PS1_SP_EVERY=<n>` log showed guest `$sp` falling about 15.5 bytes per VBlank from the start of gameplay (VBlank ~18000) while the host stack stayed level, until it reached the heap at about 20600 (`runs/20261206-020702-sp-drift`, `-020837-sp-drift2`). So this broke all gameplay, not just the menu.
    - A new stack-balance check (build with `-DPS1_SP_CHECK_BUILD`, run with `PS1_SP_CHECK=1`; every emitted function compares `$sp` on exit) named BATTLE 0x800E511C, a callback-list walker, returning 48 bytes low. It calls each callback with `lui ra,0x800E; ori ra,ra,0x513C; jr t0`. `detectInternalReturnTargets` only knew `addiu`, so the emitter returned after the first callback, skipping the rest of the list and the epilogue.
    - Fixed: the `ori` form is recognised. Stubs for branches and `j` out of a function now resume at in-function `$ra` targets too: 0x800E4B70 and a few others leave through such branches, found by the reviewer. A `$ra` write between `lui` and `ori` ends the pair.
    - Running the whole list reaches hand-written routines that are pointer-only. The new `configs/overlay_functions.txt` (read by `tools/gen_overlays.py`) lists them: 0x800E50C8, 0x800E5100 and 0x800E5110 (these two switch `$sp` to the scratchpad and back), 0x800DBA4C and 0x800E4908.
    - Result: `$sp` stays at 0x801FFxxx through VBlank 36000, or in the scratchpad during render callbacks, as intended. The only dispatch miss left is the old 0x800E7540 (`runs/20261206-022945-nocheck`, `-023447-menu-fixed4`).
  - **Menu works.** MAINMENU and the MENUx submenus (MENU6 isn't on the disc) are now in `configs/overlays.txt`. Triangle opens the COMMAND menu (Items / Status / Data / Options / Quick Manual), drawn correctly, with no dispatch misses besides 0x800E7540 (`runs/20261206-024035-menu-open2`, `disp_22711.png`).
    - The menu closes again after about 200 VBlanks, probably from `PS1_AUTO_CROSS`.
    - The first fight now plays out: with no input, Ashley reaches Game Over by VBlank ~27800 (`runs/20261206-023841-menu-open`). Before, the battle froze because the callback list stopped after its first entry.
    - The COMMAND menu shows no button icons, so the on-screen icon check needs a screen that does.
    - New `PS1_AUTO_CROSS=<period>,<until>` stops the Cross taps at a VBlank so a script can drive menus. The d-pad moves the menu cursor (`runs/20261206-024258-qmanual`, `disp_21810.png`). Cross on QUICK MANUAL during the first fight closes the menu and play resumes (`disp_21991`, `disp_22051`). *(Loop 22: expected. In VS ○ confirms and ✕ cancels.)*
    - **Icons seen on screen (Loop 19).** The new `PS1_TEX_WATCH=x,y,w,h[;...]` logs textured sprites that sample given VRAM rects. In the title, opening, first fight and COMMAND menu, nothing draws the icon cells.
      - Searching all modules for the font CLUT id 0x37FB next to uv (0,128) found BATTLE `func_800C9FE8`. It draws the four face icons while L2 is held (flag 0x800EBC78; details in docs/notes/button-icons.md).
      - The new input-script hold form `<vblank>:<button>/<vblanks>` (`22400:l2/400`) shows the panel with our Xbox icons: Y/X/B/A in a diamond, clean at 6x zoom (`runs/20261206-031207-l2panel`, `disp_22600.png`).
      - Y renders red: the font palette has no yellow.
      - The panel's d-pad is still the game's art (unmapped).
    - **All four families checked on screen (Loop 20)**, L2 panel at VBlank ~22600:
      - PlayStation: △□○✕ in the game's colours.
      - Nintendo: X/Y/A/B by position.
      - Keyboard: S/A/X/Z, the default keys.
      - Runs `runs/20261206-033518-l2-{playstation,nintendo,keyboard}`.
    - Keyboard filled only 8 of 12 slots: the L1–R2 caps are 16x12, and keycaps were only 16x16. The generator now also writes 16x12 "short" keycaps (`short` rect in icons.toml), and `IconSwap` uses whichever rect fits the slot (test `AShortVariantFillsASlotOfItsSize`). Now 12/12; the VRAM decode shows Q/W/E/R caps (`runs/20261206-033807-l2-keyboard2`, `vram_22600.bin`). At 12 px, W reads close to V.
    - **Hot-plug (Loop 20).**
      - All pads are opened, and any of them drives port 1.
      - Unplugging releases what that pad held (before, a button held as the pad dropped stayed down).
      - The last pad leaving switches prompts to the keyboard.
      - Tests: `ReleaseSourceLetsGoOfThatSourceOnly`, `UnpluggingTheLastPadGoesBackToTheKeyboard`.
      - Regression run is clean (`runs/20261206-034317-hotplug`). No real pad to test with here.
    - **Prompt settings (Loop 21).** New `[prompts]` section in controls.toml:
      - `follow` = last / controller / keyboard.
      - `style` = auto / xbox / playstation / nintendo / generic / game: the icons a pad shows; keyboard use keeps keycaps.
      - Thresholds: `mouse_distance`, `mouse_window_ms`, `mouse_events`, `stick_deadzone`, `hold_off_ms`.
      - Documented in configs/controls.example.toml. A test checks the example file loads with no errors.
      - `PS1_PROMPTS` still forces one set for test runs.
      - Verified: `follow="controller"` + `style="playstation"` with only a keyboard paints the PlayStation set (`runs/20261206-040617-prompt-cfg`).
- **Runtime tests green on Windows (Loop 21): 1285/1285.**
  - 21 failures came from tests deleting a temp disc image or memory card while still holding it open. Windows refuses that; Linux allows it. Each test now closes the file first, using new `BinReader::close()` and `VirtualFs::unloadDisc()`.
  - 2 failures were stale expectations: StoreImage/_drs send GP0(01h) Clear Cache before the C0h header, the same as LoadImage, since 2d7916c.
  - No assertions removed.
- **Other button-icon draw sites (Loop 21, mips-analyst + rood-reverse names).**
  - Every menu draws its icons through MAINMENU's `vs_mainmenu_renderButton` (0x800FFC68): ids 0–7 map to the same font-page cells, CLUT 0x37FB. The MENU8 rename screen and the MENUF "PRESS ○ BUTTON" prompt use the same cells. So the VRAM repaint covers them all with no code patches.
  - MENU8's "OK" cell (176,112) is an arrow plate, not a button; checked by decoding a local VRAM dump.
  - Details in docs/notes/button-icons.md.
  - **Seen on screen (Loop 22):** the Status screen's header icon (the □ cell) is our Xbox X, blue on a dark cap (`runs/20261206-055921-status-circle`, `disp_21840.png`; texwatch: 52 sprites at uv (16,128)). The earlier misses were scripting: the menu hadn't opened, then ✕ cancelled it.
- **Fast loading (Loop 21).** `CdromController::setFastLoad`: plain data reads (ReadN, XA bit off) deliver every 12,000 cycles. Streams, XA reads, the 4-real-sector first-sector delay and the overrun hold keep real timing. A mid-read Setmode re-applies the period.
  - On for VS via `configs/vagrant_story.toml` `fast_load`, rather than a framework default (reviewer).
  - Measured at 1× with `PS1_MOVIE_STATS`:
    - Boot: 385 sectors in the first second vs 102–145/s before.
    - New Game: 379/270/92/47 sectors over the first 4 s vs ~70–150/s over 8 s (`runs/20261206-044540-s1-base` vs `-045550-s1-fastcfg`).
  - Sound is the same: the `PS1_SPU_STATS` key-ons and peaks match (`-044826-spu-base` / `-044907-spu-fast`). Screens are right: opening cutscene and Leá Monde fade-in.
  - The game, not the drive, now caps it at ~380 sectors/s.
  - Reviewer pass done; fixes applied: kept the exact first-sector timing, Setmode mid-read, config-gated default.
  - Tests: 3 new; full suite 1288/1288.
- **Input scripts wait on game state (Loop 22).** `PS1_INPUT_SCRIPT` / `smoke.py --input` now also take:
  - `wait:<addr>=<byte>[/<max>][:<button>[@<every>]]` (or `!=`): wait for a RAM byte, optionally retrying a press while waiting.
  - `+<n>:<button>`: a press relative to the previous step.
  - Implemented in `runtime/input/input_script.h`, with 6 tests; full suite 1294/1294.
  - Recipe for the COMMAND menu: `wait:0x800F51C0=0/1200:triangle@45`. `vs_battle_menuState.currentMenu` (rood-reverse name) is 0x3F when closed and 0 when the main menu is open. Then `+90:down,+30:circle` opens Status.
  - Fixed-VBlank menu presses missed before because battle timing drifts: the first Triangle can land mid-attack.
- **All COMMAND submenus open and close (Loop 22).** One scripted walk opens each entry with ○ and backs out with ✕ (`wait:0x800F51C0=0/600:cross@60`).
  - `currentMenu` goes 0x44 Items → 0x45 Status → 0x47 Data → 0x48 Options → 0x4A Quick Manual. Each loads (byte 3 = 1, then 0) and returns to 0 (`runs/20261206-063129-menu-walk4`).
  - Screens: ITEMS with the category icons and EQUIP/SETUP; DATA with SAVE/LOAD and play time; QUICK MANUAL's topic list.
  - The cursor remembers its entry between visits, so each step needs only one Down. Down works only once the main menu has slid back (+90 VBlanks; +40 was too early).
  - Fixed: the first walk logged a new dispatch miss at BATTLE 0x800C01E0, called from MAINMENU 0x800FFC28. It's an 8-byte block-copy entry point right after another routine's tail jump, so the walker never started a function there. Added to `configs/overlay_functions.txt`. The miss is gone, and only the old 0x800E7540 remains (twice, before the menu).
  - `generated/vagrant_story_recomp.toml` (addresses only) brought up to date with the overlays added since it was last committed.
- **Regression suite (Loop 22).** `tools/regress.py` runs the checkpoints in `configs/regress.toml` through smoke.py, one after another.
  - A checkpoint passes when its `expect` regexes match run.log and nothing forbidden appears: a script wait that `TIMED OUT`, a dispatch miss other than 0x800E7540, FATAL, an exception or an assertion. Optionally the last display frame must be lit.
  - The scripts use the new waits, so a met wait is itself the check.
  - Results:
    - boot-to-new-game: lit; ends in the opening cutscene at VBlank 10503.
    - first-fight-menu: COMMAND menu open.
    - every-submenu: ids 0x44/45/47/48/4A each seen.
    - l2-shortcut-panel: flag 0x800EBC78 set, 12 slots repainted.
    - All PASS, about 5 min in total.
  - A must-fail config (an impossible wait, `/60`) reports `missing:` and `found: TIMED OUT` with exit 1.
- **Fast-forward settings (Loop 22).** controls.toml `[fast_forward]`: `speed` (2–64) and `audio = "play" | "mute"`. Documented in the example file.
  - Tests: 2 new; the example file still loads cleanly.
  - A run with `speed = 8, audio = "mute"` loads it ("2 changes", `runs/20261206-072400-ff-cfg`), and regress first-fight-menu passes.
  - Not heard: a script can't hold the host's fast-forward key, and `PS1_SPU_STATS` measures before the mute.
- **Fast loading, follow-up (Loop 22).** A temporary per-sector probe in the CD controller (not committed) found:
  - INT1→ack ≈ 5 µs, ack→take ≈ 3 µs, and within a read 85–90% of take→next INT1 gaps are under 100 µs.
  - The rest is ~10 gaps of ~15 ms per 200 sectors, one per chunk of ~20 sectors: the game issues ReadN once per frame (`runs/20261206-052429-cdprobe5`).
  - So the game, not the drive or our delivery, now paces loads. These made no difference and were reverted: wake-on-hint in the idle sleep, hint-on-take, a 1-sector seek (`cdprobe2..6`).
  - `PS1_LOAD_SPEED=4` together with fast loading runs, with sound still keyed (`runs/20261206-052623-turbo4`), but it speeds up the loading-screen music. Left as is.
  - Known test failure, pre-existing and not from this change: `HijackedReturnAddress.OrdinaryIndirectJumpStillReturns` still expects the plain return from before external-`$ra` resumes.

## 2026-12-05: Loop 16, movie data rate and dropped frames; display blanking
- **Intro movie ran at ~37% speed:** the CD delivered ~55 sectors/s during the 2×+XA STR stream (real: 150). `PS1_MOVIE_STATS=1` (new: sectors read/delivered, MDEC decodes, drive time stalled/capped, tick calls, decode spacing, once a second) showed `tick()` ran only ~60-110 times a second, delivered one sector per call and threw the rest away; `cdSlice` also dropped any gap over one frame (~300 ms/s), and only one sector was banked while the game was slow to take one (~380 ms/s).
  - Fix: the drive banks up to 16 sectors of time (`kBankSectors`), catches up gaps of up to six frames (like the VBlank schedule), and delivers the next banked sector as soon as the game acknowledges or takes the previous one (`deliverIfDue`). Now ~150 sectors/s with ~0 stall (`runs/20261205-194219-movie-bank` → `movie-bank-all`). Data loads went from ~65 to ~140 sectors/s too.
  - The movie is 15 fps on disc (STR headers: 8.75 sectors/frame, XA 1 in 8), but the game still decoded only ~9-10 frames a second, spaced 5-9 VBlanks (jerky, as the user reported). The mips-analyst mapped TITLE's player (`func_8006FA54`, notes below): it has no time-based pacing; frames drop inside libcd's `StCdInterrupt` (result code at 0x800325DC: 4 ring full, 6 frame discarded, 10 OK). A write log histogram showed **283 code-6 drops** against 529 accepted sectors: delivering the next sector right at the ack raised INT1 before the previous frame's last-sector DMA3 completion IRQ had run, and libcd ignores INT1s while that is pending (0x80039C24). On hardware INT1s are >= 6.7 ms apart, so it always runs first.
  - Fix: the ack and BFRD only raise a hint; the next banked sector goes out at the game thread's next yield point once no interrupt is pending (`Bios::setCdDeliver`; `PS1_CD_NO_YIELD_DELIVER=1` switches it off for A/B). Now **32 code-6 drops**, 13 decodes a second spaced 4-5 VBlanks (`runs/20261205-195819-movie-yield`).
  - Reviewer pass on the banking (fixes applied): the first sector never arrives in the tick that ends the ReadN seek (the libds restart hang), the overrun hold adds at most one sector per tick, no delivery from `loadDataFifo` (a DMA could re-enter itself), none while an interrupt is pending (it would overwrite INT2), XA sectors don't end a tick. Second pass: the hook only runs for native-IRQ games, and there `tick()` only banks, so every INT1 goes through the gated hook (`runs/20261205-200846-movie-gated`: 31 drops, unchanged, so the rest have another cause: decodes come every 5 VBlanks against the CD's 4, the ring fills and frames drop; next is the decode loop's speed). 4x regression `runs/20261205-200921-regress-gated`: through the opening, 0 dispatch misses.
  - **Intermittent hang** loading the opening after the title times out: 3 times in ~8 runs at 4x, also before these CD changes (`runs/20261205-191226-gp0dump`). A/B (2 runs each, `ab-yield`/`ab-noyield`) didn't reproduce it with either setting. Parked in ROADMAP.
- **TITLE movie player** (mips-analyst): loop `func_8006FA54` (init `func_8006F81C`, both from `func_80071334`); per frame `DecDCTin`, `DecDCTout` slice 0, `StGetNext` + `DecDCTvlc` (`8006F2A0`, 2000x2000 polls, re-seek `8006F4C0` on failure), wait for `isdone` (`8006F42C`), one `VSync(0)` at 0x8006FB3C, exit after 2293 VBlanks or on pad bits 0x820. The `DecDCTout` callback `8006F174` uploads 20 slices of 24x224 per 320x224 RGB24 frame and services a CD read deferred while DMA1 was busy (`StCdIntrFlag` 0x80039C14). Dec struct at 0x800DEDA8 (`isdone` +0x34).
- **Movie at full 15 fps.** The remaining drops were libcd ring overflows (`PS1_CD_OVERRUN_DIAG=1`, new: libcd state at each sector our drive drops; all had result 4 = ring full), so the decoder was the slow side. A stall sample (`runs/20261205-201654-movie-prof`) put most movie time in `MDEC_out`'s DMA1 transfer: `MDEC::readData` erased each word from the front of a `std::vector`, quadratic over a ~54k-word RGB24 frame. A read index fixes it: decodes every 4 VBlanks, 15 a second, 0 dropped frames, 0 overruns, 0 stall (`runs/20261205-201859-movie-mdecfast`). 4x regression `runs/20261205-201932-regress-mdecfast`: through the opening, 0 dispatch misses. User: playback "noticeably smoother".
- **Title menu flicker** (user report, confirmed fixed): the presenters composed the VBlank VRAM snapshot with the display area, GPUSTAT and range read live at present time, and read `displayVram_` without the lock while the game thread overwrote it (the render thread wakes on the VBlank counter bump, which came before the snapshot). Now the snapshot carries its `DisplayState`, both are copied together under the lock (`GPU::copyDisplaySnapshot`), and the snapshot happens before the counter bump. `disp_` shots now write that same snapshot (`writeDisplaySnapshotPpm`), so the filmstrip shows what the window shows. Reviewer pass applied. `runs/20261205-202803-title-snappair`: 230 consecutive menu frames identical.
- **Opening cutscene rooms are black** (user report; the user confirmed the real game shows a full polygonal room). mips-analyst mapped BATTLE's room renderer (`docs/notes/battle-room-render.md`). New `PS1_ROOM_DIAG` hooks (needs the recompiler's new overlay entry hooks, `[<OVERLAY>:]<address>` in `configs/entry_hooks.txt`; off by default) show every room gate passing, ~11k polygons/s passing NCLIP and ~95% rejected by the screen rectangle (vertices far left/below, SX saturated). A captured RTPT recomputed by hand matches our GTE exactly, room rotations are zero (matrices = view), the rotation routine and sine table are fine. So the transform is faithful to its inputs; whether the camera or loaded room match the real game needs a reference emulator at the same scene (`runs/20261205-204600-room-diag3`, `runs/20261205-204331-room-diag2`). Parked as a question.
- **Glitch before the movie** (user report): VRAM rows 448-479 (leftover title textures) showed at the bottom of the screen while the game had the display off. The presenter ignored GP1(03h) because our HLE BIOS once didn't re-enable the display after a reset; it now blanks when the game itself turns the display off (`runs/20261205-195316-preFMV-blank`: black at 930-960, movie from 993). The publisher and Squaresoft logos also show as separate screens in this run (210-510, 570-900); the user's overlap report may be the same cause.
- **ROADMAP:** text dumper/rebuilder for translations, smooth gradients + dithering toggle.

## 2026-12-05: Loop 15, speech balloons; --skipintro; port maps
- **Speech balloons fixed.** A per-frame GP0 capture (`smoke.py --gp0`, new) showed the balloon outlines are poly-lines (GP0 48/58). The GPU parsed each as one fixed-size segment, so the terminator `55555555` was decoded as a new command that swallowed the balloon's fill triangles, and later words drew streaks and stray "STR INT AGL" label sprites. Poly-lines are now read until their terminator and drawn segment by segment as vertices arrive (Gouraud too). Evidence: `runs/20261205-192327-polyline` (disp_10800, disp_12000: clean balloons and text boxes).
- **Also in the GPU:** the top-left fill rule (right and bottom edges excluded), and sprites wrap UVs at 8 bits, blend only texels with bit 15 set, and modulate by the command colour. Reviewer pass: polyline state cleared on GPU reset and GP1(01h), poly-lines logged, no length cap.
- **`--skipintro`** (`PS1_SKIP_INTRO`, default on in `smoke.py`; `--full-intro` to play it): a runtime-flagged code patch makes each logo play only its fade-out, and START is pressed once the intro movie has decoded for 30 VBlanks. The title menu is up at VBlank ~1020 instead of ~4500 (`runs/20261205-193003-skipintro`).
  - New recompiler feature: `flag:<name>` patch sets in `configs/patches.txt` compile both instruction versions and pick one with `recomp_flag("<name>")` at run time (`PS1_FLAGS`, `recomp_set_flag`).
- **Port maps:** background agents mapped VagrantStory-Port and vagrantstory_recomp/psxrecomp in full (`docs/port-maps/`).
- **ROADMAP:** fast loading VSP-style, gameplay bug reports (`docs/notes/bug-reports.md`), sound accuracy pass (user: SFX glitch, wrong effects), any disc-image format with dump verification, texture/model replacement with dumpers.

## 2026-12-05: Loop 14, the opening cutscene plays; sound; fast forward
- **Why the field stayed black:** BATTLE 0x800E6F9C "calls" 0x800DC638 with `$ra` set by hand to 0x800DB888, its own register-restore tail shared by cross-jumping. The recompiled code returned without running that tail, so s0-s5 and sp leaked; three frames up, `func_80089DC0` read garbage in s4 and took the "script warp resume" path without requesting the room's entry event. Found with the new write log and per-call r20 probes.
  - Fix: `detectExternalReturnTargets` finds `lui ra` + `ori/addiu ra` constants outside the function; after a jump out returns with `$ra` still equal to one, the function continues there (unless it was entered with that `$ra`). 28 sites in BATTLE.
- **Jump tables:** the detector follows `addiu reg, rx, lo` to rx, looks back 40 instructions, and resolves a saved register written once in the function (its prologue save/restore aside). Fixes the event-script interpreter and the text-box drawer. Tables found only this way must start inside their function.
- **Overlays:** EFFPURGE and SCREFF2 (screen blur in the opening) are now recompiled.
- **Sound:** the game was silent because its sound driver is a BIOS event handler on root counter 2 (240 Hz) and nothing delivered that event. `SetRCnt`/`StartRCnt`/`StopRCnt` now record the counter, and the VBlank pump delivers the event at the programmed rate. Key-ons start at the title screen. See `docs/notes/sound-driver.md`.
- **Fast forward:** `--speed`/`PS1_SPEED`, Tab held = `PS1_FF_SPEED`, `smoke.py --speed`. The load turbo (`PS1_LOAD_SPEED`) exists but is off: at 8× it hangs on NOW LOADING (parked in ROADMAP).
- **Reviewer passes:** external-ra and jump tables (fixes applied: entry-ra guard, prologue-slot check, novel-table guard); speed scaling (fixes applied: turbo off by default, unscaled CD hold, cap-then-scale CD time, resync in frames); root-counter events (fixes applied: one latched tick per counter, dropped if the event was disabled since).
- **Evidence:**
  - `runs/20261205-180631-field-first`: opening cutscene with the first dialogue line, 0 dispatch misses in 200 s.
  - `runs/20261205-184153-ff4-dialog`: 4×, dialogue advanced by input, the manor exterior in rain with full 3D; 0 misses.
  - `runs/20261205-185704-ff4-noturbo`: 4×, key-ons in 27 of 60 s, SPU peaks up to ~19000.
- **User reports logged in ROADMAP:** mangled speech bubbles, red-gradient backgrounds instead of geometry in the opening, slow FMV, the Squaresoft logo drawn over the publisher screen.
- **References:** PCSX-Redux, Beetle PSX, SwanStation and DuckStation cloned into `external/` (licences in `docs/references.md`, with findings from the VS ports).

## 2026-12-05: Loop 13, self-modified immediates and Windows debug tools
- **Self-modified immediates:** BATTLE's map clip code has 21 `slti`/`sltiu` whose immediates the game rewrites with `sh` (setters at 0x80098194 and 0x800981B8). `gen_overlays.py` finds them (a store whose address comes from `lui`/`addiu` and lands on an ALU-immediate instruction) and lists them as `smc_immediates`. The recompiler emits them as a 16-bit read from RAM. The overlay resident check masks those words out of its compare and hash. An smc address outside every function, or on an instruction that isn't an ALU immediate, stops the build.
- **Windows stall sampler:** `PS1_STALL_SAMPLE=<ms>` now works on Windows. It suspends the game thread, unwinds with `RtlVirtualUnwind` (inside the thread's stack bounds) and prints the frames as exe offsets. The new `tools/symbolize.py` turns them into guest function chains.
- **Write log:** `PS1_WRITE_LOG=<addr>[,<max>]` prints every CPU write to one word with the value and host stack. `symbolize.py` names the writer.
- **CD trace:** `PS1_CD_TRACE=1` logs every CD command with its parameters and LBA.
- **Reviewer pass** on the SMC and sampler work: no blockers; fixes applied (stack bounds check, duplicated thread handle, FATAL on a non-ALU smc instruction).
- **Evidence:**
  - `runs/20261205-170314-newgame-smc`: 0 dispatch misses, 21 smc immediates read from RAM.
  - `runs/20261205-171853-sampler-fixed`: 89 samples, 0 misses.
  - `runs/20261205-172635-step-wlog` and `runs/20261205-172913-mode-wlog`: after the map and model files load, `func_80089DC0` sets transition step 3 and enters event mode, and `func_800738E4` leaves it in the same frame. No event starts (eventState never written) and step 4 is never written, so the screen stays black. The CD is idle as expected; the SPU-transfer theory is ruled out. Details in `docs/notes/battle-frame.md`.
- **Next:** why the room's entry event ends at once (a missing script, or a wrong value that `func_800738E4` checks).

## 2026-12-05: Loop 12, New Game reaches the field engine (computed jumps)
- **Shared epilogues:** `tools/gen_overlays.py` now makes the targets of cross-function `j`/`b` into entry points. That's 25 in BATTLE, e.g. `b 0x800DB888` from 0x800E72C8 and `j 0x800DB89C` from 0x800E7690, which jump into another function's register-restore tail. A back-crossing check rejects any entry point that would cut a loop.
- **Hand-written block code:** new `configs/local_jumps.txt` → `[[local_jumps]]`. The BATTLE rotation unpackers at 0x800B17F0 and 0x8009874C `jr t1` into eight 0x20-byte octant blocks, and each block resumes with `addiu t9,t9,0x20; jr t9`.
  - The recompiler emits such a function from its lowest block, opening with `goto` to the entry. The listed targets become labels, and `jr $rx` matches them before dispatching.
  - The build fails if a label or `body_start` is outside the function's code range.
- **Reviewer pass:** no blockers. Applied:
  - the back-crossing check;
  - FATAL on a bad `body_start`.
  - Parked in ROADMAP: conditional cross-function branches (45 in BATTLE) and the BOOT copy of the unpacker.
- **Evidence:** `runs/20261205-164343-newgame-jumps3`, input `2700:start,4800:start,5400:start,6000:cross`:
  - 0 dispatch misses in 170 s, where before it missed at 0x800B16F4, 0x800DB888/89C and then 0x800988BC.
  - VRAM fills with the field's textures, sprites and fonts.
- **Not solved yet:** the display is almost black after New Game. Amplified ×8, it shows one small dark character figure near the bottom-left of each frame buffer and no map. Next: why the scene is dark and mispositioned (GTE screen offset / draw offset, a fade, or primitives dropped). `PS1_OT_DUMP=2600` printed nothing, so the field doesn't go through the HLE `DrawOTag` there.
- **ROADMAP additions (user requests):** a Settings menu on the title screen (nested, controller-navigable) and fast forward.

## 2026-12-05: Loop 11b, Vulkan presenter (default) with OpenGL fallback
- **New `Presenter` interface.** Implementations: `PresenterVulkan` (default) and `RendererOpenGL` (fallback). `makePresenter` picks one from `--renderer vulkan|opengl` or `PS1_RENDERER`. If Vulkan fails to start, it logs why and uses OpenGL. `PS1_VULKAN_BLOCK=1` forces that failure.
- **Vulkan loading:** through SDL (`SDL_Vulkan_LoadLibrary`, `VK_NO_PROTOTYPES`), with Khronos Vulkan-Headers v1.4.370 as a headers-only submodule (credited in THIRD_PARTY.md). No SDK or link-time loader is needed.
- **Frame path, transfer commands only:**
  1. CPU compose (shared `composeDisplay`);
  2. staging buffer → source image;
  3. nearest integer prescale;
  4. linear blit into the 4:3 viewport, like the GL sharp-bilinear look.
  - One frame in flight. The swapchain is recreated on resize, OUT_OF_DATE or SUBOPTIMAL. Present mode is MAILBOX, then IMMEDIATE, then FIFO.
- **15-bit colour** now expands as `(c<<3)|(c>>2)`, so white is 255 in both presenters and the dumps.
- **Reviewer pass applied:**
  - window-title updates used `SDL_GL_GetCurrentWindow` (null under Vulkan); now `Presenter::window()`;
  - zero-extent and incomplete-swapchain guards;
  - recreating `imageReady` after a failed submit.
- **Evidence:**
  - `runs/20261205-161504-vk-title`: Vulkan on the RTX 5080, boot → title menu, 0 dispatch misses.
  - Screen captures of the live window under Vulkan and OpenGL show the intro FMV with the same 4:3 fill and sharpness.
  - Blocked-Vulkan and forced-OpenGL runs log the fallback and run normally.
- **Next:** Phase 2, New Game → first area.

## 2026-12-05: Loop 11, guarded code patches
- **`configs/patches.txt`:** lines of the form `<set> <module> <address> <expected> <replacement>`.
  - regen writes `[[patches]]` for the `default` set, plus any sets named in `--patches dev`.
  - The recompiler swaps only the word it translates. Overlay verification still compares the original bytes, so patched overlays still verify.
  - The build fails if the original word differs from `<expected>` (tested with a wrong value: exit 1 with a FATAL line), or if a patch lands in no function.
- **First patch, the dev logo skip:** TITLE 0x8006F634 `addu s2,zero,zero` → `addiu s2,zero,331`. The Square logo plays only its fade-out.
  - Evidence: `runs/20261205-160542-logo-skip`. The movie starts around frame 840–900 instead of about 1200, with 0 dispatch misses.
  - The committed toml is built without the dev set.
- **ROADMAP:** ticked "Missing functions" (0 misses boot→title menu) and "Guarded patch/hook tables".
- **Next:**
  - Self-modifying code: its done-when needs the field, so it waits on Phase 2.
  - Vulkan presenter.
  - New Game → first area.

## 2026-12-05: Loop 10, the title menu (Sound / New Game / Continue)
- **GPU display mode:** GP1(08) bit 6 now goes to GPUSTAT 16 and bit 7 to 14; before, bit 6 landed on 23, the display-disable bit. 480-line mode is read from bits 19 and 22 (bit 20 is PAL), so the 512×480 title shows whole (`330eb9b`).
- **Interlace field:** `GPU::onVBlank` toggles GPUSTAT bit 31 (and bit 13) each VBlank in interlaced mode. libetc `VSync(0)` busy-waits for bit 31 to change, and the title loop was stuck there after the movie.
- **Boot fall-through:** boot functions that run into the next function now continue there instead of returning, the rule overlays already used. 36 boot bodies carry it; only three are reachable:
  - rcos → rsin;
  - MulMatrix2 → the MulMatrix body;
  - `func_80042998` → `func_80042A54`, a jal-target split that holds the epilogue. Before, it returned without restoring sp.
- **Missed libgte entries** (`configs/extra_functions.txt`): rcos, rsin, VectorNormal, VectorNormalSS and its shared tail, MulMatrix2 and the MulMatrix body. Overlays call them after the title.
- **Reviewer pass** applied: the VectorNormalSS and tail entries, padding stripping that keeps delay slots, and `bgez zero` counted as unconditional.
- **Evidence:** `runs/20261205-155914-title-menu2`, `disp_05640.png`: the title with SOUND / NEWGAME / CONTINUE and © 2000 SQUARE. 0 dispatch misses up to the menu.
- **After New Game** (`runs/20261205-155006-boot-fallthrough`): the screen goes black with misses in the next stage.
  - 0x800B16F4 (RA 0x800B2AE4/0x800B3270) and 0x800DB888/0x800DB89C (RA 0x800E723C/0x800E6584).
  - A jump to garbage, 0x10801080, after a CdPosToInt call at BOOT 0x80023E50.
- **Next:** Phase 2, New Game → first area. Identify the overlays loaded after New Game and the 0x80023E50 caller.

## 2026-12-05: Loop 9, the title screen renders
- **Display crop:** the presenter and the display dump honour the vertical display range (GP1 07), so the 224-line FMV no longer shows 16 lines of stray VRAM (`ca31a23`).
- **Pad input:** the game decodes libpad's receive buffers itself (`docs/notes/input.md`). libpad's own SIO exchange hangs off a kernel interrupt chain that the HLE BIOS doesn't walk, so the buffers stayed empty.
  - New recompiler feature `[[entry_hooks]]` (`configs/entry_hooks.txt`): it runs a runtime callback on entry to a translated function, which still runs. A hook on `PadInitDirect` records the buffers, and `Bios::updatePadBuffers` fills them each VBlank.
  - Start now sets the pressed word 0x8005E1D0 = 0x800, and the movie loop exits.
- **Root counters:**
  - 32-bit timer reads and writes reach the timers. Before, reads returned 0 and writes were dropped.
  - The counters now advance through the frame on a wall-clock line clock, phased to the scheduled VBlank. Lockstep keeps the old per-VBlank batch.
  - Clock sources are decoded per psx-spx (0/2 sysclock, 1/3 hblank or dotclock), and reading the mode register clears bits 11–12.
  - Why: after the movie, TITLE waits for `VSync(1) >= 248` (timer 1's hblank count), which never came.
- **Reviewer pass:** applied the scheduled-VBlank phase, the clamp at 0, the clock-source decode, read-to-clear and a warning for unused hooks.
  - Open nit: direct pad buffers are never released (no `PadStopCom` hook).
  - Crash and Rayman were not re-smoked: only the VS disc is present.
- **Evidence:** `runs/20261205-152928-title` (Start pressed at vsync 2700). `disp_05280.png` shows the VAGRANT STORY title logo over the emblem, in a 512-wide mode. 0 dispatch misses.
- **Next:**
  - the title menu (New Game / Continue): press Start or Cross on the title and reach the menu;
  - then the 18 boot functions that run off their end.

## 2026-12-05: Loop 8, the intro FMV plays with correct colour
- **Four MDEC bugs, all checked against psx-spx:**
  - **Output depth:** the decode command's depth is the 2-bit field at bits 28–27 (2 = 24-bit). Reading bit 27 alone decoded the 24-bit STR as 15-bit: wrong byte count and noise. The status register now reports depth at bits 26–25, signed at bit 24 and set-bit-15 at bit 23. Bit 25 of the command now sets pixel bit 15.
  - **Scale table:** opcode 3 (scale table) didn't record its command, so its 32 words were decoded as a quant-table upload and overwrote both quant tables with IDCT constants.
  - **RLE:** coefficients go to the inverse zigzag position, with the quant table indexed in zigzag order. The DC term is `dc * qt[0]` (it was divided by 8). `FE00` padding is skipped, and q_scale 0 is handled.
  - **IDCT:** the basis includes the 8-point DCT's ½ factor (libpress scale table 0x5A82 / 65536 = 0.354).
- **Evidence:** `runs/20261205-145841-mdec-scale`. `disp_02340.png` shows the intro FMV frame correctly: Ashley-style figure, fire background, right colours.
- **Open:** the display composer shows 240 lines while the movie is 224, so the bottom 16 lines show other VRAM. The vertical display range (GP1 07) should crop it.

## 2026-12-05: Loop 7, the title movie streams to the end of the run
- **The stall after 8–15 frames had three causes:**
  - **DMA registers ignored byte access.** libcd's `CD_dma_start` toggles DICR's channel-3 IRQ enable with `lbu`/`sb` on 0x1F8010F6, so the enable stayed on. The frame-complete callback (`data_ready_callback`) then fired after every sector instead of once per frame. That handed partial frames to the decoder, and the ring jammed at its second wrap (reason code 4). `memory.h` now routes 8- and 16-bit DMA accesses through byte lanes; a partial DICR write never acknowledges flags in other lanes.
  - **The DMA IRQ waited for the next VBlank.** It is now raised on DICR bit 31's 0→1 edge, as on hardware, and the per-VBlank level re-raise is gone. Before, a frame's first sector arrived while "last-sector DMA pending" was still set, and libcd dropped it.
  - **The CD drive delivered about 60–80 sectors/s; a 2x stream needs 150.** Three changes:
    - It now runs on wall-clock slices of at least 0.5 ms from the VBlank pump; lockstep keeps one tick per VBlank.
    - Its read clock keeps running while it waits for the game's acknowledgement.
    - Idle waits sleep in 1 ms steps and wake on any pending interrupt.
- **24-bit display:**
  - The presenter now has a 24-bit path (GPUSTAT bit 21): an RGB888 texture composed on the CPU.
  - smoke writes `disp_*.png` (the displayed image) next to the VRAM `shot_*.png`, and reports "display non-black".
- **Reviewer pass applied:** a DICR write keeps bit 31, so there are no false edges. The per-VBlank DMA IRQ is gone. The idle sleep wakes on `irqCtrl.hasPendingInterrupt()`.
- **Not run:** the reviewer asked for Crash and Rayman (HLE IRQ mode) to be smoke-tested against the new CD timing, but only the Vagrant Story disc is on this machine.
- **Evidence:** `runs/20261205-144958-review-fixes`, 50 s, zero dispatch misses.
  - DMA0 197 and DMA1 3900, i.e. 195 frames decoded.
  - 4308 CD DMAs, no stall.
  - Display shots are lit (41/49) but show blocky magenta noise, not the movie. MDEC output is the next suspect (`disp_01740.png`).

## 2026-12-05: Loop 6, title movie streams; first game art in VRAM
- **Diagnosis** (`mips-analyst`, written up in `docs/notes/title-movie.md`): TITLE's intro is the Sony STR player. Three runtime gaps stopped it.
  - **Port 2 byte reads returned 0 without consuming the data FIFO.** StCdInterrupt skips a 2340-byte sector's 12-byte prefix through port 2, so every STR header arrived shifted (reason code 5). Port 2 now reads the FIFO.
  - **XA audio sectors were delivered as data.** In XA-ADPCM mode they now go nowhere (no INT1); real XA playback is not modelled. The sector hold now also applies in XA mode: exempting it let video sectors be overwritten before they were read (code 6).
  - **The `StGetNext` poll gave up in milliseconds.** It's 2000 tries with no wait, so it timed out and re-seeked after every sector. It's now an idle loop (`configs/idle_loops.txt` 0x8006F354).
- **The game's `LoadImage` was a silent no-op.** It went through libgpu's native queue, which the `ResetGraph`/`_addque` stand-ins never set up. New `configs/hle_enable.txt` binds the runtime stand-ins for `LoadImage` and `StoreImage`. `StoreImage` now actually drains GPUREAD; before, its stub left the GPU mid-transfer.
- **DMA DICR now matches hardware:**
  - Pending flags survive writes (any write used to clear them all).
  - Flags are set only for enabled channels.
  - Bit 31 honours master enable bit 23.
- **CD drive's read-cycle counter is clamped:** an int32 overflow would have silenced the drive after about 105 s of continuous reading.
- **Native libcd:** `StSetMask` (its stand-in discarded the frame range), `CdControl`, `CdControlF` and `CdMix` now run natively. With native IRQs, their stand-ins acknowledged the drive's responses themselves.
- **New diagnostic:** `PS1_WATCH_CHANGES=1` prints `PS1_WATCH` words every frame they change.
- **Reviewer pass applied:** the `StoreImage` drain, the counter clamp, and regen checks on `hle_enable` (malformed lines, overlap with `hle_disable`, unregistered names).
- **Evidence:** `runs/20261205-142914-title-movie`, 45 s, zero dispatch misses.
  - 1028 CD DMAs.
  - MDEC: 10 DMA0 in, 160 DMA1 out, i.e. 8 movie frames decoded.
  - VRAM shows the Vagrant Story title-screen art and logo text, uploaded by the game (`shot_02520.png`), plus 24-bit movie frames.
  - The display output itself is still black.
  - Unit tests: 188 passed.
- **Open:**
  - The stream stalls after about 8 frames on code 4 (ring slot busy). The drive delivers at most one sector per host tick (about 60/s); a 2x stream needs 150/s.
  - 24-bit display output.
  - XA audio.

## 2026-12-05: Loop 5, overlay dispatch (Phase 1 item done)
- **Before:** the boot EXE's `jal` into TITLE (0x80071334) and BATTLE (0x800798A4) compiled to empty stubs, so `main` returned and `__start` hit `break 1`.
- **New `tools/gen_overlays.py`** writes `[[overlays]]` for `configs/overlays.txt`: TITLE, BATTLE, ENDING and INITBTL for now. Code ranges come from rood-reverse's splat segment types; functions from our symbol starts plus `jal` targets.
  - Function counts: TITLE 117 (39 KB of code), BATTLE 1,855 (505 KB), ENDING 54, INITBTL 11.
- **Recompiler:**
  - A `jal` into an overlay range now goes through dispatch.
  - Overlay functions have per-overlay names and stay out of the main dispatch table.
  - Dispatch chooses among an address's candidates by checking the function's bytes in RAM. It caches the choice until the next CD DMA.
  - Jump tables in overlays are read from the overlay's own bytes (TITLE 11, BATTLE 53).
- **Jump-table fix (affects the boot EXE too):** the table-base trace followed a register past an unrelated write (`sll v1,v1,2` after `lui v1,...`). It now starts before the `addu` and stops at any other write. Three boot functions moved from the generic label fallback to real switch tables (`func_8002B204`, `func_800474DC`, `func_80047B30`).
- **Evidence:** `runs/20261205-134022-overlays`, 40 s:
  - Zero dispatch misses and no exit. Before, the game exited at 14.5 s.
  - `PS1_IRQ_SAMPLE` shows interrupts landing in TITLE code (0x8006F34C, 0x8006E9C0).
  - Unit tests: 188 passed, 1 skipped.
- **Screen still black.** TITLE sits in its movie/streaming path (it calls `StFreeRing`; the MDEC routines are in TITLE). GPU traffic so far is only draw-environment (0xE3) and fill (0x02) commands.
- **Reviewer pass applied:**
  - Overlay functions keep a final delay slot that is also the next function's first word. TITLE's `func_8006ACD8` had lost its `addiu sp,sp,48`.
  - Code that runs off the end of a function now tail-calls the next one: 54 overlay functions, e.g. BATTLE 0x80098AB4. Before, it returned early.
  - A `jr ra` delay slot is no longer taken as a function start.
  - Candidates of one or two words can now match at run time.
  - The dispatch cache also checks the last hashed word.
  - The HLE CdRead copy bumps the code epoch.
  - RAM verification is opt-in per game (`[overlay_dispatch] verify_resident`, written by regen), so other ps1recomp games keep direct binding.
  - Re-verified: `runs/20261205-135350-overlays`, 40 s, zero dispatch misses; unit tests 188 passed, 1 skipped.
- The emitter now ends every body with a `return` before its out-of-function stubs; before, running off the end fell into the first stub. That touches 18 boot functions whose analyzer sizes run into data or stop after a conditional branch (logged under "Missing functions").
- Notes: `docs/notes/overlays.md`.

## 2026-12-05: Loop 4, CD reads through libds (Phase 1 item done)
- **Cause** (mips-analyst; notes in `docs/notes/cd-libds.md`): libds's ready handler checks each sector's header against the expected position and restarts the whole read on a mismatch, forever. Three controller bugs made it mismatch every time:
  1. The first DMA (3 words) took the whole sector, so the game's 512-word data DMA got nothing. The data FIFO is now read sequentially across DMAs, and a CD DMA takes only the words requested.
  2. The first sector arrived in the tick right after ReadN, before libds had installed its handler (it waits for the GetStat after ReadN). The game dropped it, then saw sector N+1 where it expected N. ReadN now has a 3-sector-time seek delay.
  3. With one drive tick per frame, the next sector could overwrite the announced one before the game read it. The drive now holds the next sector until the current one reaches the FIFO (request register BFRD or a DMA), with a 4-sector overrun timeout.
- The recompiler now stores a `break`'s address in `ctx->pc`, so CPU exception 9 names its location.
- Reviewer pass applied:
  - XA-ADPCM reads aren't held.
  - An expired hold drops the stale sector.
  - ReadN no longer resets the data FIFO.
  - The DMA length can't overflow.
  - The BREAK unit tests are updated: `ps1Recomp_tests` 188 passed, 1 skipped, in a new `build/tests` tree.
  - The reviewer's pre-existing CD gaps are parked in ROADMAP.md.
  - Re-verified: `runs/20261205-131136-cd-final`, same reads, no overruns.
- **Evidence:** `runs/20261205-130318-cd-fifo` (with `PS1_BIOS_DEBUG=1`):
  - Sector headers match the requested LBAs (63000 has header 14:02:00, then consecutive).
  - Files read at LBA 63000, 63021, 68709, 76000, **256000 (TITLE.PRG, 271 sectors into 0x80068800-0x800EF800)**, 1100, 1383.
  - Census clean, no CD timeout.
- **New stop:** after about 14 s, `main` returns, and `__start` hits its `break 1` at 0x8001F5E8. The boot EXE's calls into TITLE.PRG (0x80071334) and BATTLE.PRG (0x800798A4) are empty stubs, because overlays aren't recompiled yet. That is the next ROADMAP item. The screen is still black.

## 2026-12-05: Loop 3, boot reaches the CD read loop
- `PS1_IRQ_SAMPLE=1` (new) records the interrupted `$ra` at each native IRQ, plus the lines seen and DICR. It's how each stall below was found.
- **Stall 1, `WaitForSpuTransfer` (0x8001355C):** the SPU DMA-done callback was never registered. Turning off the `_SpuDataCallback` HLE had left an empty "STUB generated by JAL", because the analyzer omits PsyQ-matched addresses from `[[functions]]`. `tools/regen.py` now appends a `[[functions]]` entry, sized to the next known start, for each `hle_disable` address; all four are now recompiled.
- **Stall 2, `SetRCnt` retry loop (0x800139A4):** the HLE stub returned 0, while the real function returns 1. SetRCnt/StartRCnt/StopRCnt now return 1 with `native_irq` (other games unchanged).
- **Now:** the main loop runs (interrupted `$ra` is `VSync`). libds repeats Pause, Setmode 0xA0, Setloc, ReadN, GetStat, then one CD DMA into 0x80031FAC, about 30 times a second. The screen is still black. Being analyzed.
- Parked: the sound code programs root counter 2 for 240 Hz ticks (sysclk/8, target 17640). Root-counter events only arrive at VBlank rate, so music will probably play slow.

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
