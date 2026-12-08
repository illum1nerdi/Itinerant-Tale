# Junction-safe removal of agent worktrees (docs/loop-runbook.md step 2).
#
#   powershell -NoProfile -File tools/prune_worktree.ps1 agent-<id> [agent-<id> ...]
#
# For each worktree: removes every reparse point (junction/symlink) inside it
# with `cmd /c rmdir`, which deletes only the link, then checks that none is
# left, deletes the directory through a \\?\ long path (git's own remove fails
# on long submodule paths), runs `git worktree prune` and deletes the branch if
# it is fully merged. A worktree that still has a reparse point is skipped.
# It refuses locked worktrees and ones with uncommitted tracked changes.
param([Parameter(Mandatory = $true, ValueFromRemainingArguments = $true)][string[]]$Names)

$repo = Split-Path -Parent $PSScriptRoot
foreach ($name in $Names) {
    $base = Join-Path $repo ".claude\worktrees\$name"
    $long = "\\?\$base"
    if (-not (Test-Path -LiteralPath $long)) { "gone   $name"; continue }
    $locked = Test-Path -LiteralPath (Join-Path $repo ".git\worktrees\$name\locked")
    if ($locked) { "SKIP   $name (locked)"; continue }
    $dirty = git -C $base status --porcelain --untracked-files=no 2>$null
    if ($dirty) { "SKIP   $name (uncommitted changes)"; continue }
    foreach ($r in @(Get-ChildItem -LiteralPath $long -Recurse -Force -Attributes ReparsePoint -ErrorAction SilentlyContinue)) {
        cmd /c rmdir "$($r.FullName.Replace('\\?\', ''))"
    }
    $left = @(Get-ChildItem -LiteralPath $long -Recurse -Force -Attributes ReparsePoint -ErrorAction SilentlyContinue)
    if ($left.Count -gt 0) { "SKIP   $name (link left: $($left[0].FullName))"; continue }
    try { Remove-Item -LiteralPath $long -Recurse -Force -ErrorAction Stop }
    catch { "FAIL   $name $_"; continue }
    git -C $repo worktree prune
    git -C $repo branch -d "worktree-$name" 2>$null | Out-Null
    "removed $name"
}
