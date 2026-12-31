# Engine accuracy ledger

What of the PS1 our runtime has been compared with, and the result. An hourly check works through this table: one area per run, first any area whose files changed since the commit listed, then the next unchecked one. The evidence is real-console output (the `psx.log` and `vram.png` files of [ps1-tests](https://github.com/JaCzekanski/ps1-tests), MIT) and psx-spx. A difference counts only with a source and a failing test.

Not differences: deliberate enhancements (load turbo, fast forward, widescreen, filters, Modern geometry, internal resolution).

| Area | Files (`ps1recomp/ps1Runtime/src/`) | Evidence | State |
|---|---|---|---|
| GTE commands and registers | `gte.cpp` | ps1-tests `gte/test-all` (1,150 cases) | 2026-12-30: 0 of 1,150 differ (820 did, plus register reads). |
| DMA: OTC, DPCR, chopping, chain looping | `dma/`, `gpu/gpu.cpp` (processLinkedList) | `dma/*/psx.log`, psx-spx "DMA Channels" | 2026-12-31: registers, OTC and SPU reads fixed. Left as they are: four differences, listed below. |
| Timers | `timers/` | `timers/psx.log`, `timer-dump/psx.log` | 2026-12-31: speed, reset, flags and interrupt modes fixed. Left as they are: three gaps, listed below. |
| GPU: triangles, quads, fill rules, gouraud | `gpu/` | `gpu/triangle`, `gpu/quad` pictures, shaded half of `gpu/uv-interpolation` | 2026-12-31: shapes and blending matched already; Gouraud shading fixed, now 0 pixels differ. |
| GPU: lines, rectangles, clipping | `gpu/` | `gpu/lines`, `gpu/rectangles`, `gpu/clipping` pictures | 2026-12-31: rectangles and clipping matched already; lines fixed, now 0 pixels differ. |
| GPU: textures, flips, CLUT cache, UV overflow | `gpu/` | `gpu/texture-flip`, `gpu/texture-overflow`, `gpu/clut-cache` pictures, textured half of `gpu/uv-interpolation` | 2026-12-31: overflow matched already; texture coordinates fixed, now 0 pixels of `gpu/uv-interpolation` differ. Left as they are: flips and the CLUT cache, see below. |
| GPU: transparency, mask bit, VRAM copies | `gpu/` | `gpu/transparency`, `gpu/vram-to-vram-overlap` pictures, `gpu/mask-bit/psx.log`, psx-spx | 2026-12-31: blending and the mask bit matched already; overlapping copies fixed, now 0 pixels differ. Left as it is: fill rounding, see below. |
| GPU: GPUSTAT and GP0(E1h) | `gpu/` | `gpu/gpustat/psx.log`, `gpu/gp0-e1/psx.log`, psx-spx | 2026-12-31: draw mode, DMA request, read-ready bits and GP1(10h) fixed. Left as they are: four gaps, listed below. |
| MDEC | `mdec/` | `mdec/*/vram*.png`, `mdec/8bit`, `mdec/4bit` and `step-by-step-log` logs, psx-spx | 2026-12-31: full blocks without an end code fixed, no macroblock is lost any more. Left as they are: rounding and two status bits, see below. |
| SPU: registers, sweeps, pitch modulation, ADSR, reverb, noise | `spu/` | `spu/memory-transfer/psx.log`, psx-spx | 2026-12-31: ADSR, noise and reverb formulas matched already; register reads, status bits, volume sweeps and pitch modulation fixed. Left as they are: six gaps, listed below. |
| CD-ROM responses and timing | `cdrom/` | `cdrom/getloc`, `timing` and `disc-swap` logs, psx-spx | 2026-12-31: positions, error replies, Pause/Stop/Init status and reading on without Setloc fixed. Left as they are: seek status, timing, rarer commands, listed below. |
| CPU: exceptions, COP0, load delay, I/O widths | `interp/`, `cpu_exec.cpp`, `include/runtime/memory.h` | `cpu/*/psx.log`, psx-spx | 2026-12-31: I/O access widths, load delays and read-only COP0 registers fixed. Left as they are: exceptions, memory speed, cache, listed below. |
| BIOS calls | `bios/` | psx-spx "Kernel (BIOS)" | 2026-12-31: function numbers, missing string, number, timer and GPU functions, null checks and event results fixed. Left as they are: listed below. |

Checks that need the game itself (a DuckStation comparison with `tools/ds_ref.py`, regress) need the disc, so they run only on the user's PC.

## GTE, 2026-12-30

Found by replaying ps1-tests' cases. Its test program passes 1,150 of 1,150 on a console, and so do ours now; 213 of the cases run as a unit test (`GteConsoleVectors`).

- **Lighting (NCS, NCT, NCCS, NCCT, NCDS, NCDT):** the back colour was added twice, once in the light-matrix step, which has no translation.
- **Depth-cued lighting (NCDS, NCDT, CDP):** the primitive's own colour was ignored, and NCDS/NCDT pushed two colours into the FIFO instead of one.
- **Depth cue (all of them):** the step towards the far colour goes through IR1-3 and saturates there; ours didn't.
- **Perspective divide:** 175 of the reciprocal table's 257 entries were off by a little. For H=512, 19% of the depths tried gave a different quotient, by at most 0.1%.
- **RTPS/RTPT:** screen X/Y come from the saturated IR1/IR2, not MAC1/MAC2; SZ3 keeps bits above 31; the IR3 flag has its own rule.
- **MVMVA:** the far-colour translation bug and the "fourth matrix" leftovers are now as on hardware.
- **FLAG:** MAC1-3 overflow is judged at 44 bits, not 32, and four of its six bits were in the wrong place.
- **Registers:** 16-bit ones read back sign- or zero-extended, IRGB/ORGB saturate, SXYP mirrors SXY2.

Cost: RTPT went from 54 to 69 ns on the cloud machine.

## DMA, 2026-12-31

Fixed, each with a unit test (`test_dma.cpp`):

- **OTC (channel 6):** always a backward burst. The sync-mode, direction and step bits don't stick, and CHCR reads back `00000002h` as in `otc-test`. Ours skipped the transfer in modes 2 and 3.
- **SPU reads (channel 4 to RAM):** delivered zeros, now sound RAM (`dpcr` test).
- **GPU reads (channel 2 to RAM):** delivered zeros, now the VRAM pixels asked for with GP0(C0h). Vagrant Story reads VRAM through the runtime's own StoreImage, so it wasn't affected.
- **CHCR:** unused bits read 0.
- **MADR and BCR:** slice mode ends with the end address and a block count of 0, a linked list with its end marker, a chopped burst with a word count of 0. Burst mode ignores BCR's upper half.
- **Linked lists** end at any address with bit 23 set, not only FFFFFFh.

Known differences, not changed, because only the game itself can show whether a change is safe:

- **DPCR:** channels 2 and 6 are forced on, standing in for the BIOS's start-up; a console honours a game that turns them off.
- **DICR:** psx-spx says a channel flag needs bit 23 as well as its own enable, that enables don't count towards bit 31, and that bits 0-6 choose interrupts per slice. The movie and CD code runs on these interrupts.
- **Transfer time:** transfers take no guest time. `chopping` measured 2,200 to 82,000 cycles for 8 KB on a console.
- **Endless lists:** a list that points at itself is stopped after 65,536 nodes and reported finished; a console stays busy.

## Timers, 2026-12-31

Fixed, each with a unit test (`TimerConsole` in `test_timers.cpp`):

- **Speed on the system clock:** 1.6 times too fast. A scanline was counted as 3,413 CPU cycles, but that figure is in GPU video clocks; it is 2,146 at our 60 Hz. The hblank count, which the game's VSync waits on, was right.
- **Reset at the target:** also raised the FFFFh flag and its interrupt. On the system clock the counter now spends two cycles at 0, so the period is target + 2 as measured.
- **Mode register:** bit 10 (interrupt request) was missing, and bits 13-15 read back what was written.
- **Toggle mode:** interrupts on every second hit in repeat mode, not every one.
- **FFFFh flag:** set on reaching FFFFh, not one clock later.
- **Timer 2:** sync modes 0 and 3 stop it, and its divide-by-8 no longer drops the remainder of each line.

Vagrant Story's music tick doesn't use these counters (it is delivered by `rootCounterEvents` in `main_host.cpp`), so its tempo is unchanged.

Known gaps, not changed; no use of them by the game is known:

- **Timer 0's dot clock** never ticks.
- **Hblank/vblank sync modes** of timers 0 and 1 are ignored. Mode 3 (wait for one blank, then run free) simply runs at once.
- **Target 0**, and a target written while the counter already equals it: no console recording says what happens, so they are unmodelled.

## Triangles and quads, 2026-12-31

Compared by drawing the test programs' scenes and comparing all of VRAM with the pictures a console produced; three of these comparisons are unit tests (`ConsolePicture*` in `test_gpu_rasterizer.cpp`).

- **Right already:** which pixels a triangle or quad covers, seams between quads, and B/2+F/2 blending (`gpu/quad`: 0 pixels differ), and the dither pattern.
- **Fixed: Gouraud shading** was up to one 15-bit step too dark (26,162 pixels of `gpu/triangle`). A console steps the colour with 12 fraction bits, cuts each gradient towards zero, and starts half a step up at the leftmost vertex.

Not changed: the display-only passes (internal resolution above 1x, and widescreen) interpolate exactly and cut down, so there the colours stay as they were.

## Lines, rectangles and clipping, 2026-12-31

- **Right already:** every rectangle command, all 32 with the four blend modes, textured and flat (`gpu/rectangles`: 0 pixels differ, once its scene is redrawn as often as its endless loop had done), and which pixels the drawing area cuts off (`gpu/clipping`; its random colours weren't compared).
- **Fixed: lines** (986 pixels of `gpu/lines` differed, now 0; unit test `ConsolePictureLines`):
  - A slanted line stepped sideways a pixel early or late in places. A console always walks it from left to right in fixed point.
  - Flat lines are dithered, unlike flat polygons.
  - Shaded lines were up to one 15-bit step too dark, as shaded polygons were.

Not changed: the widescreen buffer walks its lines by itself, so there they look as before.

## Textures, 2026-12-31

- **Right already:** a polygon whose texture runs past the edge of VRAM (`gpu/texture-overflow`: 0 pixels differ).
- **Fixed: texture coordinates on polygons** were cut down to the texel below; a console rounds to the nearest, with the same steps as Gouraud colour. A stretched or shrunk texture sat up to half a texel off (15,860 pixels of `gpu/uv-interpolation`, now 0; unit test `ConsolePictureTextureCoordinatesOfEveryWidth`). Textures drawn at one texel per pixel, as most menus are, look the same.

Known differences, not changed:

- **Texture flips** (GP0(E1h) bits 12 and 13): ignored. Only later consoles have them (psx-spx), so a game can't rely on them. The picture of `gpu/texture-flip` comes from a console that does.
- **CLUT cache:** a console keeps using the old palette when one is overwritten without a cache clear, or while a rectangle draws over its own. Ours always reads the live palette (921 pixels of `gpu/clut-cache`, five rows). No use of it by the game is known.

Not changed: the display-only passes (internal resolution above 1x, and widescreen) still cut down. They sample between pixels, where rounding would pull in the texel past a texture's edge.

## Transparency, mask bit and VRAM copies, 2026-12-31

- **Right already:** the four blend modes (`gpu/transparency`: 0 pixels differ) and the mask bit (`gpu/mask-bit`: all five results).
- **Fixed: overlapping copies.** When a VRAM block is copied a little to its right, over itself, a console copies each row from the right, so the row arrives whole; ours repeated its first pixels (3,335 pixels of `gpu/vram-to-vram-overlap`, now 0; unit test `ConsolePictureOverlappingCopies`). Rows still go top to bottom, so a copy one line down smears, as on the console.
- **Fixed: transfer sizes** are cut to 1024 x 512 (psx-spx); ours took larger ones as they came. LoadImage and StoreImage cut theirs too, as PsyQ does.

Known differences, not changed:

- **Fill rounding:** a console starts a GP0(02h) fill at a multiple of 16 and rounds its width up to one (psx-spx). Ours fills exactly what was asked. Our ClearImage uses that command for every width, where PsyQ draws a rectangle for the odd ones, so ClearImage has to change first or it would clear too much.
- **Copies across VRAM's edge:** no console recording says in which order an overlapping one goes.

## GPU status register, 2026-12-31

Fixed, each with a unit test (`ConsoleDrawModeInGpustat`, `ConsoleReadyAndDmaRequestBits`, `GpuInfoRegisters`):

- **Draw mode:** bits 0-10 always read 0. They now show the last GP0(E1h), and a textured polygon's page changes bits 0-8 (all ten results of `gp0-e1`, with GP1(09h) and bit 15).
- **DMA request (bit 25)** always read 0; it now follows the direction set with GP1(04h), as in `gpustat`'s idle readings.
- **Ready to send (bit 27)** never came on during a VRAM read.
- **GP1(10h):** the texture window read back wrong (each field 8 times too large), and unused indices cleared the last value instead of leaving it. 11h-1Fh and 40h-FFh mirror the lower commands (psx-spx).

Known gaps, not changed:

- **Busy (bits 26 and 28):** our GPU draws at once, so they always read ready, also between a command's words. A console clears them while it draws.
- **Odd and even lines (bit 31):** in 240-line modes a console flips it every scanline; ours stays 0.
- **GPU interrupt (bit 24, GP0(1Fh), GP1(02h))** isn't modelled. psx-spx knows of no game that needs it.
- **GP1(00h)** keeps the display on and its area, because our BIOS stand-in doesn't set them again.

## MDEC (movie decoder), 2026-12-31

- **Fixed: full blocks.** A block whose 64th coefficient is given ends there and needs no end code (psx-spx). Ours read one more halfword, the start of the next block, and lost its place: `mdec/8bit` and `4bit` gave no picture, `step-by-step-log` 3 of 4 macroblocks and `mdec/frame` 296 of 300. All come out whole now (unit tests `FullBlocksNeedNoEndCode`, `ConsoleEightBitBlock`).

Known differences, not changed:

- **Rounding:** with the blocks in place, `mdec/frame` in 24-bit has 67 to 71% of the colour bytes exact, the rest nearly all 1 or 2 levels off (at most 4 of 255); in 15-bit 92% are exact and none is more than 1 of 31 off. About 1,300 combinations of rounding in the two IDCT passes were tried, SwanStation's arithmetic among them. The best reached 78% in 24-bit and none was exact, so the console's arithmetic isn't known yet and ours stays.
- **Status bits:** we decode a command once all of its words are in, so the input queue never reads full (bit 30) and the current block (bits 16-18) always reads 4. A console shows both while it decodes.

## SPU, 2026-12-31

`spu/memory-transfer` is the only console log for sound (all passes); the rest follows psx-spx. Right already: ADPCM decoding, the Gaussian table, the envelope for each voice, noise, the reverb formula, the transfer mode bits in the status register.

Fixed, each with a unit test in `test_spu.cpp`:

- **Registers read back as written.** Reverb settings, the noise, reverb and pitch-modulation voice masks, the IRQ address and 1F801DACh (`testDtcRegister`) read 0. The transfer address read back the moving position; a console keeps the written one. Current volumes (1F801DB8h, 1F801E00h) read 0 and now show where a sweep is.
- **Status (1F801DAEh):** the interrupt flag (bit 6, until acknowledged) and the DMA request (bits 7-9).
- **ENDX** is read-only; writing cleared its bits.
- **Pitch modulation** used the previous voice's raw sample; a console uses its output after the envelope. The pitch counts as signed there.
- **Volume sweeps with the negative phase** jumped to the inverted volume; they now run down through zero, and at the stopped rate stay put.
- **Release at rate 1Fh** never steps.

Known gaps, not changed:

- **SPU off and mute (1F801DAAh bits 15 and 14)** are ignored: voices play either way, and interrupts don't need bit 15. Before changing it, look at the game's value on the PC (`PS1_SPU_STATS=1` prints SPUCNT; bits 15 and 14 should be set), because a wrong guess would silence it.
- **Interrupts** come from voices only, not from data transfers, reverb or the capture buffers, and a second one can come before the first is acknowledged. The game's cutscene streaming runs on these, so this needs the disc too.
- **Capture buffers** (the first 4 KB of sound RAM, status bit 11) aren't written.
- **Transfers** are instant, so the busy bit never shows, and data goes to sound RAM whatever the transfer mode is.
- **Reverb:** a reflection volume (vIIR) of -8000h negates its result on a console.
- **Order of steps:** left and right reverb run in the same tick here, one after the other on a console.

## CD-ROM, 2026-12-31

The game reads files with GetStat, Pause, Setmode, Setloc and ReadN each time, so most of what was wrong doesn't touch it. Fast loading is ours on purpose and unchanged.

Fixed, each with a unit test in `test_cdrom_commands.cpp`:

- **GetlocL** made up a header (mode 1, no subheader, the next sector during a read). It now gives the header and subheader of the last sector read or seeked to, and fails with error 80h before the first one and while a read still seeks (`cdrom/getloc`: IRQ 5 after power-on, mode 2 later, still valid after Init).
- **GetlocP** repeated the disc time as the track time; a console counts from 00:02:00.
- **Read without a new Setloc** started over at the old target. A read in progress goes on, a paused one resumes at the last sector (psx-spx "Setloc, Read, Pause").
- **Errors:** INT5 lacked status bit 0. Setloc refuses invalid positions (10h) and missing parameters (20h). GetTD knows its track parameter, and takes the disc's end from the image.
- **Status in the first response:** Pause still shows the read, Stop still shows the motor.
- **Getparam** left out its null byte, **Init** sets mode 20h, and the **parameter-empty bit** (1F801800h bit 3) was inverted.

Known differences, not changed:

- **Seek status:** a console shows bit 6 (42h in `cdrom/getloc`) until a read's seek is done, then bit 5. Ours shows bit 5 at once. The game's library waits for bit 5 before it goes on, so this changes when loads continue and needs the disc.
- **Timing** (`cdrom/timing`): commands answer at once (a console takes about 45,000 to 58,000 cycles on average), Pause completes in 10,000 cycles (about 1,000,000), a first sector takes 4 sector times. Sector rates match: 445,000 to 446,000 cycles at 1x and 222,300 at 2x, against our 451,584 and 225,792, less than the 2% the test's own counting may be off.
- **After a seek or Pause** a console's head stands a few sectors off the target ([00:02:11] for [00:02:16]); ours stands on it. Positions before 00:02:00 and past the disc's end aren't modelled, nor is a failed seek.
- **Rarer commands** answer "invalid": Forward, Backward, MotorOn, SetSession, Reset, GetQ, ReadTOC. Sync (00h) is acknowledged, where psx-spx lists an error. Play makes no sound. The game uses none of them as far as is known.
- **Opening the lid** and an empty drive aren't modelled.
- **Reading past the end** of the response or data FIFO gives 0; a console repeats old bytes.

## CPU, 2026-12-31

Arithmetic, division by zero, unaligned loads and stores, and branches matched already.

Fixed, each with a unit test (`test_memory.cpp`, `test_interpreter.cpp`):

- **Byte and halfword writes to I/O:** SB and SH put the whole register on the bus. DMA registers took only the bytes addressed; interrupt mask and status, timers and the SPU ignored bytes (`cpu/io-access-bitwidth`).
- **Byte and halfword reads** of GPUSTAT, MDECSTAT, I_STAT and I_MASK, and byte reads of the SPU, gave 0.
- **Wide CD-ROM accesses** hit one port several times (`18181818h`); ours went on to the next port or did one access.
- **Controller port:** JOY_MODE keeps only its real bits, JOY_CTRL reads 0 after a reset, a halfword write to JOY_DATA sends.
- **Expansion region 2** reads FFh.
- **Load delay** also holds for LWL, LWR, MFC0, MFC2 and CFC2, and for a load right after a load.
- **COP0:** PRID is 2; EPC, BadVaddr, TAR and most of CAUSE can't be written.

Known differences, not changed. The game isn't known to depend on any:

- **Exceptions** are only raised for BREAK. Overflow in ADD, ADDI and SUB wraps, misaligned accesses work, invalid opcodes and disabled coprocessors do nothing (`cpu/cop` expects "coprocessor unusable"), and unmapped addresses read 0. RFE does nothing, because the runtime restores the status itself after an interrupt.
- **Speed:** instructions and memory accesses take no guest time (`cpu/access-time`); the clock is real time.
- **Load delay across blocks:** a load in a branch's delay slot is finished before the target runs. What two loads in a row to the same register leave for the third instruction isn't documented.
- **Cache:** the isolate-cache bit does nothing, code changes take effect at once, and memory-control registers read 0.
- **Code in I/O registers** (`cpu/code-in-io` runs it from the SPU and DMA ports) stops with an error.
- **Unused halfwords** of timer and interrupt registers read 0, where a console leaves bus garbage.

## BIOS calls, 2026-12-31

There is no console log for these; the source is psx-spx "Kernel (BIOS)". The calls Vagrant Story is known to make through the table (`strlen`, `memcpy`, `memset`, `rand`) already gave the right result for ordinary arguments.

Fixed, each with a unit test (mostly `test_bios_syscalls.cpp`):

- **Function numbers:** abs, labs, calloc, realloc, _exit, puts, SysEnqIntRP, SysDeqIntRP and SysInitMemory sat at another function's number. A(ADh) reset the CD drive; it is `_card_auto`. The runtime's own library wrappers moved along.
- **Missing functions:** todigit, atoi, atol, atob, strtol, strtoul, strpbrk, strstr, the timer functions B(02h) to B(06h), gpu_send_dma, gpu_abort_dma, card_write_test, the file and console functions in table A, and those that only return 0.
- **GPU_dw** takes a rectangle and its pixels, not a list of command words.
- **Null pointers and lengths past 7FFFFFFFh** are refused by the string and memory functions.
- **Results** of longjmp with 0, GPU_cw, GPU_cwp, SendGP1Command, and Close-, Enable- and DisableEvent (always 1).
- **Callback events** (mode 1000h) never read as ready.
- **File handles** start at 2; 0 and 1 are the console's.
- **Critical sections** entered with the SYSCALL instruction switch SR bits 0 and 10 and report 1 or 0, as the library version did already.

Known differences, not changed:

- **UnDeliverEvent** does nothing. Card calls finish at once here, so a game that starts one and then clears its events would lose the completion. Needs a save and a load with the disc.
- **A(42h) and A(43h)** are Load and Exec; ours serve firstfile and nextfile there, which the runtime's library wrappers call. Loading programs isn't implemented.
- **Events:** descriptors count from 0, not F1000000h, and are in save states. WaitEvent returns instead of blocking. A disabled event remembers a delivery until it is enabled.
- **Bugs left out:** memcmp and bcmp return the difference of the wrong bytes on a console, and memmove garbles some overlaps.
- **Not implemented:** strspn, strcspn (psx-spx itself is unsure of them), strtok, qsort, lsearch, bsearch, atof, threads, the Kanji font, getc and putc, GetSystemInfo, SetMem and format. ChangeClearRCnt always reports 0 as the old flag.
- **printf** ignores field widths; it only goes to the log.
- **Speed:** calls take no guest time.
