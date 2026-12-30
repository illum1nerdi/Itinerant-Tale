# Game notes

Our own analysis of Vagrant Story's code: addresses, structures, roles of globals, and how subsystems fit together. One file per topic (e.g. `irq.md`, `cdrom.md`, `overlays.md`).

Write findings in our own words. Never paste disassembly spans, game code or game data here: this repo is public (see CLAUDE.md, "Never commit game data").

- [irq.md](irq.md): interrupt dispatch (libetc) and native delivery.
- [cd-libds.md](cd-libds.md): CD reads through libds's ready system, and what the CD controller must do.
- [overlays.md](overlays.md): overlay slots, recompilation and content-verified dispatch.
- [title-movie.md](title-movie.md): TITLE's STR movie player, StCdInterrupt reason codes, stream variables.
- [input.md](input.md): how the game reads the pad (buffers, decoder, pressed/repeat words), and the VSync(1)/timer 1 wait.
- [battle-frame.md](battle-frame.md): the BATTLE frame flip, scene gates (render enable, play mode, screen transition), events and sound-load flags.
- [debug-actions.md](debug-actions.md): the debug Fill inventory and Max level actions: inventory and item record layouts, learned arts/abilities/spells, area names.
- [framebuffer-effects.md](framebuffer-effects.md): which GPU features VS uses (blend modes, mask bit, fills, copies, texture window, dither), its framebuffer-textured effects, and how each was checked against psx-spx.
- [international.md](international.md): design for the Japanese and European releases (detection, per-release recompilation and address tables, LibCrypt and 50 Hz, game-text differences) and for translating the port's own text (string tables, fonts, workflow).
- [hardware-renderer.md](hardware-renderer.md): design for internal resolution, texture filtering, widescreen and 4:3 cutscenes (hybrid: 1x VRAM authoritative plus an N× display shadow), with the order of work.
- [model-replacement.md](model-replacement.md): weapon model dump (WEP to glTF) and replacement (finding the WEP in RAM, per-bone GTE capture, drawing a glTF in the display-only passes).
- [performance.md](performance.md): `PS1_PROFILE=1` per-frame host timings (stages, how to read), the 1x/4x baseline and what a multi-core split targets first.
- [latency.md](latency.md): host-added input and display latency, the `PS1_LATENCY=1` probe, late input polling (`[input] late_poll`) and the Vulkan vs OpenGL baseline table.
- [accuracy.md](accuracy.md): the hourly accuracy check's ledger: which PS1 parts were compared with real-console results, and what differed.
