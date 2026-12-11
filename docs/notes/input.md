# Controller input

From the `mips-analyst` pass on 2026-12-05. BOOT addresses unless marked otherwise.

## How the game reads the pad
- **Init:** `func_80042998` calls `PadInitDirect(0x8005DFF0, 0x8005E012)` (port 1 and port 2 receive buffers, 34 bytes each). Then it calls `func_80043034` for each port (mode and actuator setup) and `PadStartCom`, and sets `0x80055C88 = 1` (soft-reset combo enabled).
- **Per frame:** `func_80043940`. It is called from the TITLE loops (including the movie frame loop at TITLE 0x8006FB44), from `vs_battle_exec`+0x78 and from ENDING.
  - It calls the decoder `func_800430F4(port, buf)`: port 0x00 with buf1, port 0x10 with buf2.
  - State `0x8005E238 = btn0 | btn1 << 16`. Previous state is at 0x8005E1C0.
  - Pressed `0x8005E1D0 = cur & ~prev`. Released `0x80055C78 = prev & ~cur`.
  - Hold counters at 0x80055C90[32]. Repeat `0x8005DFDC` starts after 20 frames, then fires every 4.
  - Start+Select+L1+R1+L2+R2 (0x90F) soft-resets through `func_80042364`.
- **Decoder `func_800430F4`:**
  - `buf[0] != 0` means no data: it returns 0 and the sticks read 0x80.
  - Buttons are `~((buf[2] << 8) | buf[3]) & 0xFFFF`, the standard active-low pair.
  - Bit layout: 15 Left, 14 Down, 13 Right, 12 Up, 11 Start, 10 R3, 9 L3, 8 Select, 7 Square, 6 Cross, 5 Circle, 4 Triangle, 3 R1, 2 L1, 1 R2, 0 L2.
  - Buttons are read only when `PadInfoMode(port, 1, 0)` returns 0, 4, 5, 7 or more (not 1–3 or 6). libpad's port-0 mode byte is 0x8003FDA8 (struct 0x8003FCC0 + 0xE8).
  - Modes 5 and 7 (analog) also read the sticks: `buf[6], buf[7]` = lx, ly and `buf[4], buf[5]` = rx, ry. Mode 7 maps the left stick to the d-pad.
  - The game's own per-port struct is at 0x80050190, stride 11. The game rewrites it every frame, so don't poke it.
- **TITLE movie skip:** the frame loop exits when `pressed & 0x820` (Start or Circle) is set.

## Why the runtime fills the buffers itself
- libpad's own exchange runs from a kernel interrupt chain node at 0x8003FC00, priority 2 (`testVsync` 0x8002BDE8, then `pollPadsOnVsync` 0x8002BE50). `_padStartCom` enqueues it with SysEnqIntRP.
- The HLE BIOS doesn't walk interrupt chains, so libpad never touches SIO0 and the buffers stay empty.
- **What the runtime does instead:** an entry hook on `PadInitDirect` (0x8002DCC4, `configs/entry_hooks.txt`) records the two buffers. `Bios::updatePadBuffers` then writes `[status 0, id 0x41, lo, hi]` into them each VBlank, the format InitPAD buffers already use, and `0xFF` for an empty port. The original PadInitDirect still runs.
- **Known runtime bug, not yet fixed:** `syscall_c.cpp` numbers the C0 calls one off. Per psx-spx, C0:02 is SysEnqIntRP and C0:03 is SysDeqIntRP. Both cases only return 0 today, so it has no effect yet.
- **Analog:** not written yet (only 4 bytes, id 0x41). The ROADMAP's controller item covers analog and the stick-to-camera rules.

## Root counter 1 and VSync(1)
- libetc `VSync(1)` (BOOT 0x8001F6C4) reads timer 1 with `lw` and returns the hblank count since the last VBlank.
- After the movie, TITLE `func_8006FE30` loops until `VSync(1) >= 248`.
- **This needed two runtime fixes:**
  - 32-bit timer reads (they returned 0).
  - Timers that advance through the frame by a wall-clock line clock, instead of 263 lines in one batch at VBlank.

## Rumble (force feedback)
- libpad's actuator pair is the game's per-port record at 0x80050190 (stride 11): `+8` is motor 0 (the small, on/off motor, bit 0) and `+9` is motor 1 (the large motor, 0-255). `func_80043034` registers it with `PadSetAct(port, rec+8, 2)` and the alignment table `00 01 FF FF FF FF` (0x8004A51C). A pad that reports mode 0 (digital) gets `40 00`, which decodes to off.
- Under the HLE BIOS libpad never sends it, so `pumpGameRumble` (main_host.cpp) reads the pair at the game TOML key [input] rumble_actuator_addr (VS: 0x80050198/9; on other releases it is ported as the record base +8, "input.rumble_record") every VBlank, only while port 1 has a pad, into `InputController::rumble()` (runtime/input/rumble.h). The host loop hands the decoded levels to `SDL_GameControllerRumble(low = large motor, high = small motor, 150 ms)`, at each change and every 60 ms while on; no refresh for 150 ms stops it.
- A guest that really drives SIO0 (a `01 42 00 <small> <large>` poll on a DualShock) is decoded by `InputController::processSioTransfer` into the same state. Not used by VS.
- Settings: settings.toml `[controller] rumble = true|false`, `rumble_strength = 0-100`; `PS1_RUMBLE=0|1` and `PS1_RUMBLE_STRENGTH=<n>` override. No Settings menu row yet.
- Seen in the first fight (regress `rumble-fight`): each sword hit sends the large motor a short burst, bytes about 0x20, 0x60-0x80, 0x4D, 0x38, 0x00 over ~8 frames. The small motor byte stayed 0x40 (off). Traps were not exercised.
- The game's own vibration option is honoured because the game writes zeros when it is off (not verified in a run: the option was left at its default).