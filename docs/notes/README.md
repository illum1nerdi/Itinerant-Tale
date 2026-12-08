# Game notes

Our own analysis of Vagrant Story's code: addresses, structures, roles of globals, and how subsystems fit together. One file per topic (e.g. `irq.md`, `cdrom.md`, `overlays.md`).

Write findings in our own words. Never paste disassembly spans, game code or game data here: this repo is public (see CLAUDE.md, "Never commit game data").

- [irq.md](irq.md): interrupt dispatch (libetc) and native delivery.
- [cd-libds.md](cd-libds.md): CD reads through libds's ready system, and what the CD controller must do.
- [overlays.md](overlays.md): overlay slots, recompilation and content-verified dispatch.
- [dispatch-targets.md](dispatch-targets.md): static sweep for code reached through dispatch that is no entry (hand-made `$ra`, pointers, cross-function branches), `tools/dispatch_targets.py`.
- [title-movie.md](title-movie.md): TITLE's STR movie player, StCdInterrupt reason codes, stream variables.
- [input.md](input.md): how the game reads the pad (buffers, decoder, pressed/repeat words), and the VSync(1)/timer 1 wait.
- [battle-frame.md](battle-frame.md): the BATTLE frame flip, scene gates (render enable, play mode, screen transition), events and sound-load flags.
- [debug-actions.md](debug-actions.md): the debug Fill inventory and Max level actions: inventory and item record layouts, learned arts/abilities/spells, area names.
- [framebuffer-effects.md](framebuffer-effects.md): which GPU features VS uses (blend modes, mask bit, fills, copies, texture window, dither), its framebuffer-textured effects, and how each was checked against psx-spx.
- [international.md](international.md): design for the Japanese and European releases (detection, per-release recompilation and address tables, LibCrypt and 50 Hz, game-text differences) and for translating the port's own text (string tables, fonts, workflow).
- [hardware-renderer.md](hardware-renderer.md): design for internal resolution, texture filtering, widescreen and 4:3 cutscenes (hybrid: 1x VRAM authoritative plus an N× display shadow), with the order of work.
- [model-replacement.md](model-replacement.md): weapon model dump (WEP to glTF) and replacement (finding the WEP in RAM, per-bone GTE capture, drawing a glTF in the display-only passes).
