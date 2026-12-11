# PAL discs at 60 Hz vs 50 Hz

Settings > Motion > **PAL 50 Hz** (`[display] pal_50hz`, `PS1_PAL50=0/1`) appears only
with a PAL disc and is off by default, so PAL discs run at 60 Hz (PAL60). When it is on,
VBlanks come at 50 Hz, the line clock counts 314 lines and the CD gets a 50 Hz frame's
worth of time. The paced-presentation lock (BFI / Classic Framerate) is skipped at 50 Hz.

## What PAL60 changes (EU SLES-02754 vs USA, mips-analyst 2026-12-10)

- No EU game code checks the video mode at run time. PAL support is build-time
  constants only. Gameplay (VSync arguments, the frame skip at 0x8005E24C, animation)
  is identical to the USA build, so **at 60 Hz the EU game runs at USA speed**.
- **Music** is ticked by root counter 2 at 240 Hz (sysclk/8, target 0x44E8) in
  both builds, so its tempo doesn't follow the VBlank rate.
- These VBlank-counted timers were scaled by 5/6 in the PAL build, so they run 20%
  fast at 60 Hz:
  - play-time clock: 50 frames a second (EU 0x80042BE0 `slti 50`; USA 60);
  - title movie cutoff: 1911 VBlanks (TITLE 0x8006FB64; USA 2293), so the last
    ~6 s of the title movie are cut; safety timeout 3667 (0x8006FA30; USA 4401);
  - title logo hold: 282/314/281 (0x8006F654..F75C; USA 332/364/331);
  - ending credits timeline: ENDING data from 0x8006E3FC (`08 nn <u16>` records),
    plus 2561 at 0x8006F31C (USA 3073). The credits end about 1/6 before the music.
- `DISPENV.screen.y` is 38 (USA 8). This changes only the display position.

## Possible fixes (not done)

- When an EU disc runs at 60 Hz, patch those constants back to the USA values:
  - BOOT 0x80042BE0: 0x28630032 -> 0x2863003C;
  - TITLE 0x8006FB64 -> 2293 and 0x8006FA30 -> 4401;
  - the title logo values;
  - ENDING, record by record.
- Or run TITLE and ENDING at 50 Hz.
- FR and DE haven't been compared yet; their LibCrypt code matches EU's.
