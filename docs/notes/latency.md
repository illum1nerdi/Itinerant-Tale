# Input and display latency

Host-side latency of the port: how long after a button press the game reads it, and how long after a guest VBlank the picture is on the glass. Probe: `PS1_LATENCY=1`. Guard: the `latency-paced` regress checkpoint. Option: late input polling (`[input] late_poll`).

## What the host adds

1. **Press -> pad read.** The game reads the pad once per VBlank: the guest VBlank pump latches the host button state (`InputController::latchFrame`, `Bios::updatePadBuffers`). A key or pad press reaches that state only when the main thread drains SDL events. The drain runs once per host loop iteration.
   - Unpaced (BFI and Classic Framerate off): the loop waits at most 1 ms for an event, so the drain is never more than about a millisecond before the latch. Nothing to gain.
   - Display-paced (BFI or Classic Framerate on): the loop blocks on the refresh and drains right after it, up to a whole frame before the latch (the guest VBlank is phase-locked about 5 ms before a 60 Hz slot starts). A press arriving in that gap waits a frame longer.
2. **Guest VBlank -> photon.** The picture is snapshotted at the VBlank; paced, it is presented at the next refresh and lit one refresh later (FIFO, one frame queued at most): about 12.9 ms at 120 Hz. Unpaced the present call returns about 1.5 ms after the VBlank (a lower bound: the photon time of an unpaced swap is up to a refresh later and unmeasured).

## Late input polling

`[input] late_poll = true` in controls.toml (default `false`), or `PS1_LATE_POLL=0|1`. `PS1_LATE_POLL_LEAD_US` (default 1500, range 200-8000) is how long before the predicted latch the drain runs.

- Only while display-paced. At the top of the host loop (`PacedPresenting::latePollWait`) the loop predicts the next guest VBlank from the last one (`vblankTime` + the slot period) and sleeps until `lead` before it, if that is within one refresh (`latePollWaitNs`, `runtime/input/late_poll.h`); otherwise it drains at once, as before. At 60 Hz the one drain per frame moves from just after the refresh to just before the latch. At 120 Hz and up the loop still drains every refresh, and the last drain before the latch is the late one.
- The sleep always ends about 6.5 ms before the next refresh, so presenting is not delayed. It is skipped during fast forward. A menu that pauses the game never reaches it.
- **Guards (reviewer fixes):** the sleep is skipped unless the guest VBlank is locked to the display (`pacingShared().lock`) and `currentSpeed() == 1.0` (load turbo and fast forward move VBlanks off the predicted schedule, as the pump also treats them), and it ends at least 2 ms before the next refresh (`latePollWaitNs` `limitNs`, clamped), so a paced present is never missed. **Vulkan only:** Vulkan acquires its image at the refresh, so rendering after the sleep is unaffected; GL/GLES render after the sleep and would have about 6.5 ms for the frame, so there the option logs `[input] late poll: unsupported on <renderer>` and stays off. (The OpenGL rows in the table below were taken before this restriction.)
- **Slow drain:** if the drain itself overruns the lead (a burst of events, a stalled compositor), the drain lands after the latch and the press waits a frame, as it would have without the option. The loop does not skip rendering to make up for it.
- Off, the code path is one early return: input behaves bit for bit as before.
- Pure logic (`latePollWaitNs`) and the measurement (`PollProbe`) are unit-tested in `test_late_poll.cpp`.

### The probe line

With `PS1_LATENCY=1` every 10 s the log has, besides the `[latency] paced|unpaced` VBlank -> photon line,

`[latency] input (late poll on|off, paced|unpaced): ... last event drain -> latch ... expected press -> pad read delay ... worst-case delay ...`

Per pad latch: the frame is the period P since the previous latch, `a` the time of the frame's last drain after the previous latch. A press lands uniformly in the frame; one before the last drain (fraction a/P) is read at this latch, one after it misses and is read a frame later. Expected delay = [a (P - a/2) + (P - a)(P + (P - a)/2)] / P, worst case = 2P - a. Unpaced both are about P/2 and P: the floor of sampling the pad once per frame, 8.3 ms and 16.7 ms.

This is the host-added part only. It does not include the game's own reaction (VS reads the pad, then draws the result next frame or later) or the display's own lag.

## Baseline table (2026-12-09, provisional)

Build of this branch, 120 Hz display (RTX 5080), Wine Cellar field, from the `opening` save state, `PS1_LOAD_TURBO=0`, speed 1, 40 s, `PS1_LATENCY=1`; median of the three 10 s windows. Other agents' games were running on the machine (2-6 other `ItinerantTale.exe` at the time: see the load column), so treat the absolute numbers as provisional; the paced Vulkan rows repeated to within 0.05 ms across three runs under different load. Run dirs are under `runs/` (ignored).

BFI off is unpaced (the late poll does nothing). BFI on is Full frame at 120 Hz (1 lit + 1 black per 60 Hz slot). Times in ms.

| Presenter | BFI | late_poll | VBlank -> photon (avg / p95) | last drain -> latch (avg) | press -> pad read, expected (avg / p95) | worst case (avg) | other games | run dir |
|---|---|---|---|---|---|---|---|---|
| Vulkan | off | (n/a) | 1.46 / 2.12 (present returns) | 0.24 | 8.58 / 15.39 | 16.9 | 4-5 | 20261209-114007 |
| Vulkan | full | off | 12.89 / 13.24 | 3.68 | 12.02 / 12.56 | 20.4 | 2-3 | 20261209-114456 |
| Vulkan | full | on | 12.90 / 13.22 | 1.19 | 9.53 / 10.25 | 17.9 | 3-5 | 20261209-114547 |
| Vulkan | full | off (repeat) | 12.88 / 13.19 | 3.70 | 12.03 / 12.55 | 20.4 | 5-6 | 20261209-114638 |
| Vulkan | full | on (repeat) | 12.89 / 13.22 | 1.18 | 9.52 / 10.19 | 17.9 | 6 | 20261209-114728 |
| OpenGL | off | (n/a) | 1.70 / 2.30 (present returns) | 0.40 | 8.75 / 15.57 | 17.1 | 3-5 | 20261209-114222 |
| OpenGL | full | off | 12.90 / 13.24 | 3.77 | 12.11 / 12.64 | 20.4 | 2-5 | 20261209-114313 |
| OpenGL | full | on | 12.86 / 13.25 | 1.19 | 9.52 / 10.21 | 17.9 | 2 | 20261209-114355 |

(Unpaced p95 of the expected delay is high because a few frames have no drain in them under load; the average is the floor, P/2 = 8.3.)

What it shows:

- **Late poll at 120 Hz BFI: -2.5 ms expected, -2.5 ms worst case**, the same on Vulkan and OpenGL. It moves nothing in VBlank -> photon (12.9 ms either way): the two are independent and add.
- **Vulkan and OpenGL are the same** within 0.2 ms in every row. (Unpaced, the present call returns a little sooner on Vulkan: 1.46 vs 1.70 ms.)
- **BFI costs input latency, not only photon latency**: paced without late poll the expected press -> read delay is 12.0 ms against 8.6 unpaced (+3.4), and the picture comes about 11 ms later than the present-returns lower bound. With late poll the paced input delay is within 1 ms of unpaced.
- **Modelled for a 60 Hz display (not measured: the machine's display is 120 Hz and the test tools never change the display mode)**: with k = 1 the one drain per frame sits about 2 ms after the refresh, i.e. `a` about 7 ms into a 16.7 ms frame, giving an expected delay of about 18 ms without late poll against about 10 ms with it (-8 ms). The gain is larger the slower the display.
- At the default settings (BFI off, Classic Framerate off) the path is unpaced and the late poll is a no-op.

## Recommendation

Default `late_poll` to **on** once a reviewer has gone over the timing (see PROGRESS): it only acts while display-paced, costs nothing otherwise, takes 2.5 ms (120 Hz) to about 8 ms (60 Hz) off the expected input delay of every paced run, and does not move the picture. The only way it can hurt is a drain that lands after the latch (the press then waits a frame, as it would have anyway) or a poll wake-up that overruns the refresh; the lead (1.5 ms) leaves about 6.5 ms of slack to the refresh.

## Not done

- A Settings row for it (another worker is changing the Settings rows).
- Measured numbers on a 60 Hz display, and the unpaced photon time (needs a photodiode or a high-speed camera: the host cannot see the scanout).
- A true press-to-photon number with a synthetic press (inject an SDL key event at a random time and read the pad word and the first presented frame that shows the guest's reaction). The numbers above are the host-added part only.
