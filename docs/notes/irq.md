# Interrupts in Vagrant Story

Our analysis of how the game takes interrupts and how the runtime delivers them (`[runtime] native_irq = true`).

## Guest side (PsyQ libetc, recompiled)

- `startIntr` (0x8001FA68) sets up the dispatcher once:
  - It calls `setjmp` on a buffer at 0x80031084, then overwrites the buffer's SP with libetc's own interrupt stack.
  - The code right after `setjmp` is `if (setjmp(buf)) trapIntr();`. The buffer's saved PC is therefore 0x8001FAD0 (`beq v0, zero`), not a function start.
  - It registers the buffer with `HookEntryInt` (B(19h), the stub at 0x80026954), then starts the VBlank and DMA sub-dispatchers (`startIntrVSync` 0x8001FF94, `startIntrDMA` 0x800200B4).
- `trapIntr` (0x8001FB40) runs on each interrupt: it reads I_STAT & I_MASK, acknowledges each bit, calls the per-line handler, and ends with `ReturnFromException` (B(17h), stub at 0x80026934).
- The VBlank handler increments `Vcount` at 0x80032114.
- `v_wait` (0x8001F83C) is the VSync wait. It allows `timeout << 15` loop iterations (about 32,768 per frame on hardware) before printing "VSync: timeout". Its back edge is the `bne` at 0x8001F8BC.
- Enter/ExitCriticalSection are syscall stubs at 0x80026974 / 0x80026984.

## Runtime side

- Yield points (`Bios::drainPendingCallbacks`) take an interrupt when the HookEntryInt buffer is set, SR has IEc (bit 0) and IM2 (bit 10), and I_STAT & I_MASK is non-zero. `Bios::deliverNativeIrq` saves the CPU context, loads the buffer's registers (v0 = 1), and calls the handler. B(17h) throws an unwind that the entry point catches before restoring the context.
- Because recompiled code can only be entered at a function, the setjmp-guard shape at the buffer's PC (`beq v0,zero` / delay slot / `jal X`) is decoded, and `X` is called directly.
- The runtime's PsyQ HLE previously sent HookEntryInt to C(01h) SysEnqIntRP, so the buffer was never recorded. With `native_irq` it goes to B(19h).
- The Enter/ExitCriticalSection HLE stubs now clear and set SR.IEc with `native_irq`.
- The `v_wait` back edge is listed in `configs/idle_loops.txt`, so the recompiler emits `Bios::idleWait()` there. That sleeps until the next VBlank tick is due, ticks it, then delivers the interrupt, so each loop iteration sees `Vcount` move and the iteration timeout can't trip.
- `configs/hle_disable.txt` turns off HLE replacements that don't fit: `VSyncCallback` (the game's own dispatcher has to read its callback), and three wrong-twin matches (`_SpuDataCallback`/`_SpuCallback` matched as `CdDataCallback`, libds `DsMix` matched as `CdMix`).
