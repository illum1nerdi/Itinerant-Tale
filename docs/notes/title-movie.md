# TITLE.PRG movie player (STR intro)

Facts from the `mips-analyst` pass on 2026-12-05. Addresses are TITLE (slot 0x80068800) unless marked BOOT.

## Player (Sony libpress/libcds sample layout)
- **Functions:**
  - strInit 0x8006F108: DecDCTReset, DecDCToutCallback(0x8006F174), StSetRing(64 sectors), StSetStream(mode 1 = 24-bit), strKickCD.
  - Frame loop 0x8006FA54, called from 0x80071334+0xA8:
    1. DecDCTin
    2. DecDCTout (first slice)
    3. strNext 0x8006F2A0
    4. strSync 0x8006F42C (polls `isdone`)
    5. VSync
    6. PutDispEnv
  - DMA1 callback (strCallback) 0x8006F174:
    - Services a sector that StCdInterrupt deferred.
    - Calls LoadImage for the finished slice (BOOT 0x800288FC).
    - Chains the next slice's DecDCTout.
    - Sets `isdone` after the last slice.
  - strNext 0x8006F2A0 calls the StGetNext wrapper 0x8006F328: 2000×2000 polls **with no wait**.
    - On timeout it calls StGetBackloc and then strKickCD 0x8006F4C0 (Setloc, Setmode 0x80, VSync(3), DsRead2).
    - Natively the poll timed out in milliseconds, which re-seeked every sector. It is now an idle loop (`configs/idle_loops.txt` 0x8006F354).
  - strEnd 0x8006F954. Timeout poll 0x8006FA04 (4401 VBlanks).
- **Decoder state at 0x800DEDA8:**

  | Offset | Field |
  |---|---|
  | +0, +4 | VLC buffers |
  | +8 | VLC buffer index |
  | +0xC, +0x10 | slice image buffers |
  | +0x14 | image buffer index |
  | +0x18 | RECT[2] |
  | +0x28 | rectid |
  | +0x2C | current slice RECT |
  | +0x34 | isdone |

- libpress is in TITLE: DecDCTReset 0x80071D9C, DecDCTin 0x80071EF4, DecDCTout 0x80071F70, DecDCToutCallback 0x8007202C. Its register table is at 0x80075C54. Nothing polls MDEC or DMA1: completion comes only from the DMA1 IRQ.

## StCdInterrupt (BOOT 0x80022564)
- **Reason code at 0x800325DC.** Watch it with `PS1_WATCH=0x800325DC PS1_WATCH_CHANGES=1`.

  | Code | Meaning |
  |---|---|
  | 1 | deferred: DMA1 busy in 24-bit mode |
  | 3 | seek error |
  | 4 | ring slot busy |
  | 5 | bad id or channel |
  | 6 | sequence resync |
  | 7 | end frame |
  | 8, 9 | ring full |
  | 10 | accepted |

- **Order of operations:**
  1. BFRD.
  2. If `0x80039C80 == 0` (DsRead2 mode had bit 0x20 set, 2340-byte sectors), **12 bytes are read from port 2** (MSF + subheader).
  3. DMA3 of the 32-byte STR header.
  4. Checks, then a DMA3 of 2016 bytes into the ring. CD_dma_start (BOOT 0x80022EAC) spins on port 0 bit 6 (DRQSTS) before it starts.
- **Stream variables (0x80039Cxx):**

  | Address | Variable |
  |---|---|
  | 08 | current frame |
  | 0C | expected sector |
  | 10 | mode |
  | 1C / 3C | start / end frame |
  | 20 | channel |
  | 24 | last-sector DMA pending |
  | 2C | ring index |
  | 40 | mask active |
  | 44 | data destination |
  | 48 / 4C | ring base / ring size |
  | 80 | "no 12-byte skip" flag |
  | 9C | end callback |
  | A0 | current header slot |

- Ring layout: size×32-byte headers, then size×2016-byte data areas.
- setIntrDMA (BOOT 0x80020280) does a DICR read-modify-write with mask 0x00FFFFFF, then ORs in `1<<(16+ch) | 0x800000`.

## Disc
- The movie starts at LBA 257000: Mode 2 Form 1 video sectors (submode 0x48), 9 sectors a frame, 320×224, 24-bit.
- Every 8th sector is XA audio (submode 0x64). With Setmode bit 6, the drive sends those to the SPU and raises no INT1.

## Runtime fixes this needed
- **CD port 2:** reads now consume the data FIFO. Before, every header arrived shifted by 12 bytes (code 5).
- **XA sectors:**
  - In XA mode, audio sectors are not delivered as data.
  - The sector hold also applies in XA mode. Before, video sectors were overwritten before they were read (code 6).
- **DMA DICR:**
  - Pending flags survive writes.
  - Flags are set only for enabled channels.
  - Bit 31 honours the master enable (bit 23).
- **libgpu:** LoadImage and StoreImage now run as runtime stand-ins (`configs/hle_enable.txt`), because ResetGraph and _addque are already stand-ins and the native queue was never set up.
- **Ring slot status:**

  | Status | Meaning | Set by |
  |---|---|---|
  | 0 | free | — |
  | 1 | wrap marker | — |
  | 2 | frame complete | `data_ready_callback` 0x80022214, on the frame's first slot only |
  | 3 | sector DMA started | — |
  | 4 | held by the consumer | StGetNext |

  - StFreeRing frees `nsectors` slots, and only if their status is 4.
  - StGetNext reads only `ring[read index 0x80039C34]`.
  - Write index 0x80039C2C, frame start 0x80039C30.
- **Why the callback must fire once per frame:** `data_ready_callback` runs from the DMA3 IRQ, and CD_dma_start enables DICR bit 19 (byte write to 0x1F8010F6) only for a frame's last sector. That needs DMA byte-lane register access and a DMA IRQ raised at completion (Loop 7).
- **MDEC (Loop 8):** the decode command's depth is the 2-bit field at bits 28–27 (the movie uses 2 = 24-bit). Opcode 3 (scale table) must record its command, otherwise its 32 words overwrite the quant tables. RLE and IDCT follow psx-spx (inverse zigzag, DC = dc·qt[0], ½ basis factor).
- **Display:** the frame is 224 lines in a 240-line mode; the presenter crops to the vertical display range (GP1 07).
- **XA audio (2026-12-06):** the stream is read with Setmode 0xE0 (2x, XA-ADPCM, 2340-byte sectors, no filter) and ReadS at LBA 257000. Its XA channel is stereo 37.8 kHz 4-bit. After the video's last frame (the player exits after 2293 VBlanks, ~38 s) the title menu comes up while the stream keeps running: the XA channel carries on as the title music for another ~37 s, until the game pauses the drive and starts its sequenced music. The game no longer takes the video sectors then, so the drive must keep the disc's pace on its own (`CdromController::passSectors`); holding for them played ~2 XA sectors a second. Decoder: `runtime/cdrom/xa_adpcm.*`; CD input mix: `SPU::pushXaSamples`.
- **Open:**
  - Start doesn't skip the movie: the game's pad words (0x8005E1D0) stay 0, and libpad never touches the SIO registers under the HLE BIOS.
