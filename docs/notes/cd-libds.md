# CD reads in Vagrant Story (libds "ready system")

Our analysis of how the game streams files, and what it needs from the CD controller.

## Guest side

- `diskUpdate` (`func_800443CC`, call at 0x80044558) reads with `DsPacket(0xA0, &disk+0x1C, CdlReadN, func_80044148, -1)`. Mode 0xA0 is double speed with whole 0x924-byte sectors. The read state struct is at 0x80055D10: +0 state, +4 sectors done, +8 sector count, +0x14 destination, +0x1C DslLOC.
- The DsPacket core (`func_80023DAC`) queues Pause (09), Setmode (0E), Setloc (02), then the command, then GetStat (01).
- When the packet completes, `func_80044148` calls `DsStartReadySystem` (0x80026264) with the game's sector callback `func_80043FB4` and retry count -1 (infinite).
  - Globals: 0x80032804 expected LBA (-1 = unset), 0x80032808 last LBA reported, 0x8003280C user callback, 0x80032810 retry flag, 0x80032814 retry count, 0x80032824 active flag.
  - DS_lastmode is at 0x800326A9 and DS_lastpos (BCD M,S,F of the last Setloc) at 0x800326AA.
- On each INT1, the ready handler `func_80026360`:
  1. DMAs 3 words, the header and subheader (raw sector offsets 0x0C-0x17), to a stack buffer, via `CD_getsector` (`func_80021E5C`). That function writes request register 0x80 (BFRD), sets BCR = 0x10000 | words, spins on CD status bit 6, then starts the DMA.
  2. Decodes header bytes 0..2 (BCD MSF) with `DsPosToInt` (0x80025A68) and compares them with the expected LBA. Expected starts at DS_lastpos and goes up by one for each matching sector.
  3. On a match, it calls `func_80043FB4`, which DMAs the 512 words of user data from the same sector. On a mismatch, it restarts the whole Pause/Setmode/Setloc/ReadN sequence via `func_800266F4`, forever (retry count -1). This path has no VSync timeout.

## What the CD controller must do

- **The data FIFO is sequential across DMAs.** The second DMA continues at sector offset 12 + 12. Our controller used to hand the whole sector to the first DMA and then drop it.
- **The first sector must arrive after the ready handler is installed.** That happens only after the GetStat that follows ReadN's acknowledge completes. If the drive delivers the first sector right away, the game drops it (request register 0), and the handler then sees sector N+1 while expecting N. That restarted the read about 30 times a second. Real drives take at least a seek time; we use 3 sector times.
- **The drive must not overwrite an announced sector before it is read.** Hardware buffers sectors; our controller is ticked once per frame, so it holds the next sector until the current one has been loaded into the FIFO (BFRD or a DMA), with an overrun timeout.

## Boot reads (first 15 s)

LBA 63000, 63021, 68709, 76000, then 256000 (TITLE.PRG: 271 sectors into 0x80068800-0x800F0000), then 1100 and 1383.
