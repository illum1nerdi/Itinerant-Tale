# LibCrypt on the PAL discs

All three PAL releases (Europe SLES-02754, France SLES-02755, Germany
SLES-02756) carry LibCrypt. Without it New Game hangs on NOW LOADING.

## The check (same code and addresses on all three discs)

- `main` (0x800430F4) calls the check 0x800421B0 at 0x8004314C when the title
  result [0x800509E8] is New Game or Continue.
- It reads LBA 1479 (`/BATTLE/BOG.DAT`, 2 KB), then a CD state machine
  (0x80010B14..0x80010DAC, setup 0x80010AA4) probes 16 places from the table
  at 0x80010AD4 (BCD `{mm, ss, ff_start, ff_T}`): Setloc + ReadS, then GetlocP
  once per INT1. A probe is a 1 bit when GetlocP never reports T nor T+5 (the
  drive drops a Q frame with a bad CRC and keeps the last good position).
  Bits go MSB first into COP0 BPC ($3); BDA ($5) counts probes and BDAM ($9)
  points into the table. After the probes it issues GetID.
- The key, as `key | key << 16`, XORs the 2 KB; the byte sum must equal
  [0x8004AA78] = 0x1ED1F, else the game spins at 0x80042350.
- The decrypted buffer is freed; nothing else uses it.

## Keys

Exactly one key of 65,536 passes each disc's checksum:

| Disc | Serial | Key |
|---|---|---|
| Europe | SLES-02754 | 0x1FC1 |
| France | SLES-02755 | 0x5917 |
| Germany | SLES-02756 | 0xE076 |

## Emulation (runtime/cdrom/libcrypt.h)

- The modified sectors come from an `.sbi` beside the image, else from the
  release's key mapped through psx-spx's fixed sector table (bit 15 = the
  first row; four sectors per 1 bit, two on minute 03 and two backups on
  minute 09).
- `CdromController::cmdGetLocP`: while reading, Q is the sector last read; a
  modified sector reports the previous good one.
- The callback and IRQ returns in `bios.cpp` keep COP0 $3/$5/$6/$7/$9/$11 as
  the handler left them (hardware never restores them). Restoring them reset
  BDAM to probe 0, so the check restarted forever.
- GetID completes with INT2 (a licensed disc) and "SCEx" by region; INT5 left
  the state machine waiting.

Found with mips-analyst on 2026-12-10; psx-spx "CDROM Protection - LibCrypt".
