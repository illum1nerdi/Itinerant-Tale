# Loop runbook (scheduled task)


> **Paused (2026-12-08, user decision):** the scheduled task is off; the loop runs as one `/loop` in a single main session again. This runbook still describes each iteration's steps.

The autonomous loop runs as a local scheduled task (`itinerant-loop`, every 20 minutes). Each run is a **fresh session**. Nothing carries over in chat, so every piece of state lives in files:

- `ROADMAP.md`: what's next.
- `PROGRESS.md`: what happened. Its top section, **"Loop state"**, lists in-flight agent branches and the merge queue.
- `.git/loop-reports/<branch>.md`: an agent's final report. The agent writes it as its last step. Its existence means "done, ready to review".
- `.git/itinerant-loop.lock`: the lock (below).

The `.git/` paths are never committed and are shared by every worktree.

## One run

0. **Visible to the user remotely** (user requirement, 2026-12-08: they follow runs from their phone).
   - At the start, try `mcp__ccd_session_mgmt__set_remote_control` with `session_id: "self"` and `enabled: true`. If it's refused, carry on: the monitor session turns it on from outside.
   - Read "Feedback from the user" in PROGRESS.md and act on it first.
   - If the user writes in this run's session, copy their words into that section with the date, so later runs see them.
1. **Lock.**
   - If `.git/itinerant-loop.lock` exists and its timestamp is under 90 minutes old, another run (or an interactive session) is working. Exit at once with a one-line note.
   - Otherwise write the current ISO time to it.
   - Rewrite it whenever a step takes long (for example, before and after a regress).
   - Delete it as the last thing you do, even after a failure.
2. **Disk check and garbage collection** (user request, 2026-12-08: storage is limited).
   - Read free space on C: (`df -h /c` or `Get-PSDrive C`).
   - **Every run, once something is merged:** remove that agent's worktree, junction-safe, with `powershell -NoProfile -File tools/prune_worktree.ps1 agent-<id> ...` (it removes every reparse point, checks none is left, then deletes through a `\\?\` long path). Don't hand-roll this in Git Bash: on 2026-12-08 a `cmd //c "dir /AL /B ..."` check quoted wrong, found no junctions and let `git worktree remove --force` run with them in place (git did not follow them, but don't rely on it). Delete the branch if it's fully merged. Delete `runs/` directories older than 3 days.
   - **Under 60 GB free:** also remove stale unmerged worktrees: agents not in "Loop state" and untouched for over 2 days. Keep their branches unless they're empty or marked superseded. Don't dispatch new agents until free space is back above 60 GB.
   - **Under 30 GB free:** dispatch nothing. Note it under "Questions for the user" and only merge and clean.
3. **Read** CLAUDE.md, the "Loop state" section of PROGRESS.md, and the first unchecked items of the current ROADMAP phase.
4. **Merge finished work, one branch at a time.**
   - For each branch with a report in `.git/loop-reports/`, read the report and look at its contact sheet: one or two images.
   - Get a `reviewer` pass if the change is risky (CLAUDE.md lists what counts).
   - Merge with `--no-ff`, then build. Run the unit tests and `python -I tools/regress.py -j 2`; interp is the default.
   - Regress save states live in `game_assets/test_fixtures/states`, shared by every worktree through the junction. They are keyed by exe hash, so parallel worktrees with different builds coexist; only states unused for 12 h (or oldest beyond 2 GB, never within the last hour) are pruned. Nothing else to clean up by hand.
   - If everything passes, add a PROGRESS entry, then commit and push following CLAUDE.md.
   - Move the report to `.git/loop-reports/merged/`.
   - Send the user the branch's contact sheet (`SendUserFile`, display render) with a one-line caption saying what's on it. Do the same for any new contact sheet a run produces.
   - If it fails, send the branch back: dispatch an implementer with the failure.
5. **Dispatch new work.**
   - Pick unchecked ROADMAP items that are independent of each other and of in-flight branches.
   - Respect CLAUDE.md "Keep token use down": at most 8 agents in flight across all runs, counting the "Loop state" list, and at most 2 Opus.
   - Use the `implementer` agent with `isolation: "worktree"` and a short prompt: task, done-when, contact-sheet path, the commit trailer.
   - The prompt must end with: "As your last step, write your final report to `C:\GitHub_Repos\Itinerant-Tale\.git\loop-reports\<your branch>.md`."
6. **Update "Loop state"** in PROGRESS.md with the in-flight branches, what each is doing, and when it was dispatched. Then commit and push.
7. **Report:** finish with a three-line summary: what merged (with test results), what was dispatched, and free disk space. If a decision is needed, ask it as a question.
8. **End the run:** delete the lock and finish. Don't wait for agents; a later run merges them.

## Rules that matter here

- **Timing-sensitive measurements:** take them only when no other game copies are running (at most 1–2 on the machine).
- **Test windows never take focus:** `PS1_NO_FOCUS` is on by default in smoke.py.
- **Interpreter only:** the recompiled build is mothballed.
- **Design questions:** genuine design questions for the user go under "Questions for the user" in PROGRESS.md; then move on.
- **Keep the run's own context small:** read summaries, not logs, and one or two screenshots at most.
