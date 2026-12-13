# Post-link check for Microsoft.Terminal.Control.dll (x64) on the CSI parameter fast path in StateMachine::ProcessString.
# In non-PGO builds SGR-heavy output measured 5-12% slower when the old per-character block straddled an extra 64-byte line,
# and PGO ignores TerminalControl.order, so placement can't be pinned.
#
# The function is found in the linker map; its loops are found in the disassembly. A digit test is the instruction shape
# movzx r32,word ptr [..*2]; lea r32,[r64-30h]; cmp r16,9. With -RequireRobust (the build's mode) the gate is the smallest loop
# (backward branch, < 0x100 bytes) containing a digit test: it must span at most MaxLines lines at all four 16-byte placements
# of the function. Without it, the legacy block (a loop head just before a digit test, through the branch after the ';'
# compare, cmp r32,3Bh; jcc) must span at most MaxLines at its actual address. Both are reported.
# If code changes so the legacy shape isn't found, this only warns (and fails in -RequireRobust mode if no digit loop is found).
# A missing ProcessString fails -RequireRobust, and a non-zero dumpbin exit fails in every mode: an unchecked layout never passes.
param(
    [Parameter(Mandatory)][string]$MapFile,
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$Dumpbin,
    [int]$MaxLines = 2,
    [switch]$RequireRobust
)
$ErrorActionPreference = 'Stop'
$tag = 'HotPathLayout'
$name = '?ProcessString@StateMachine@VirtualTerminal@Console@Microsoft@@QEAAXV?$basic_string_view@_WU?$char_traits@_W@std@@@std@@@Z'

$start = $null
$addrs = [System.Collections.Generic.List[uint64]]::new()
foreach ($line in [System.IO.File]::ReadLines($MapFile)) {
    $t = $line.Trim() -split '\s+'
    if ($t.Count -ge 3 -and $t[0] -match '^[0-9a-fA-F]{4}:[0-9a-fA-F]{8}$' -and $t[2] -match '^[0-9a-fA-F]{16}$') {
        $a = [Convert]::ToUInt64($t[2], 16)
        $addrs.Add($a)
        if ($t[1] -ceq $name) { $start = $a }
    }
}
if ($null -eq $start) {
    if ($RequireRobust) {
        Write-Output "${MapFile}: error ${tag}: StateMachine::ProcessString not found in the map; the required layout can't be checked."
        exit 1
    }
    Write-Output "${MapFile}: warning ${tag}: StateMachine::ProcessString not found in the map; layout not checked."
    exit 0
}
$end = [uint64](($addrs | Where-Object { $_ -gt $start } | Measure-Object -Minimum).Minimum)
if (-not $end) { $end = $start + 0x2000 }

# A failed or partial disassembly must not be evaluated: dumpbin's exit code is checked before its output is parsed.
$global:LASTEXITCODE = 0
$disasm = @(& $Dumpbin /nologo /disasm:nobytes ('/range:0x{0:x},0x{1:x}' -f $start, ($end - 1)) $Dll)
$dumpExit = $LASTEXITCODE
if ($dumpExit -ne 0) {
    Write-Output "${Dll}: error ${tag}: dumpbin exited with $dumpExit; layout not checked."
    exit 1
}
$instructions = @(foreach ($l in $disasm) {
    if ($l -match '^\s+([0-9A-F]{16}): (\S+)\s*(.*)$') {
        [pscustomobject]@{ a = [Convert]::ToUInt64($Matches[1], 16); op = $Matches[2]; args = $Matches[3].Trim() }
    }
})
# Loop heads: targets of backward branches within the function.
$heads = @($instructions | Where-Object { $_.op -like 'j*' -and $_.args -match '^([0-9A-F]{16})$' } | ForEach-Object {
    $target = [Convert]::ToUInt64($Matches[1], 16)
    if ($target -lt $_.a -and $target -ge $start) { $target }
})
$blockStart = $null
$blockEnd = $null
for ($i = 0; $i -lt $instructions.Count - 2 -and $null -eq $blockStart; $i++) {
    if ($instructions[$i].op -eq 'movzx' -and $instructions[$i].args -match '^\w+,word ptr \[.*\*2\]$' -and
        $instructions[$i + 1].op -eq 'lea' -and $instructions[$i + 1].args -match '^\w+,\[\w+-30h\]$' -and
        $instructions[$i + 2].op -eq 'cmp' -and $instructions[$i + 2].args -match '^\w+,9$') {
        $a = $instructions[$i].a
        if (-not ($heads | Where-Object { $_ -le $a -and $_ + 16 -ge $a })) { continue }
        for ($k = $i + 3; $k -lt $instructions.Count - 2; $k++) {
            if ($instructions[$k].op -eq 'cmp' -and $instructions[$k].args -match '^\w+,3Bh$' -and $instructions[$k + 1].op -like 'j*') {
                $blockStart = $a
                $blockEnd = $instructions[$k + 2].a - 1
                break
            }
        }
    }
}
$rva = $start - 0x180000000

# Placement robustness: every small loop (backward branch, at most 0x100 bytes) that contains a digit test, measured at its
# actual address and at the 4 possible 16-byte shifts of the function start (the linker and PGO only guarantee 16-byte function
# alignment). With -RequireRobust a loop whose worst case exceeds MaxLines fails the check.
$digitTests = @(for ($i = 0; $i -lt $instructions.Count - 2; $i++) {
    if ($instructions[$i].op -eq 'movzx' -and $instructions[$i].args -match '^\w+,word ptr \[.*\*2\]$' -and
        $instructions[$i + 1].op -eq 'lea' -and $instructions[$i + 1].args -match '^\w+,\[\w+-30h\]$' -and
        $instructions[$i + 2].op -eq 'cmp' -and $instructions[$i + 2].args -match '^\w+,9$') { $instructions[$i].a }
})
$loops = @($(for ($i = 0; $i -lt $instructions.Count - 1; $i++) {
    $ins = $instructions[$i]
    if ($ins.op -like 'j*' -and $ins.args -match '^([0-9A-F]{16})$') {
        $target = [Convert]::ToUInt64($Matches[1], 16)
        $last = $instructions[$i + 1].a - 1
        if ($target -lt $ins.a -and $target -ge $start -and $last - $target -lt 0x100 -and ($digitTests | Where-Object { $_ -ge $target -and $_ -le $last })) {
            $worst = (0..3 | ForEach-Object { $s = [uint64](16 * $_); [math]::Floor(($last + $s) / 64) - [math]::Floor(($target + $s) / 64) + 1 } | Measure-Object -Maximum).Maximum
            [pscustomobject]@{ from = $target - $start; to = $last - $start; bytes = $last - $target + 1; lines = [math]::Floor($last / 64) - [math]::Floor($target / 64) + 1; worst = $worst }
        }
    }
}) | Sort-Object from, to -Unique)
$robust = ($loops | ForEach-Object { '+0x{0:x}..+0x{1:x} ({2} B, {3} line(s), worst {4})' -f $_.from, $_.to, $_.bytes, $_.lines, $_.worst }) -join '; '
# With -RequireRobust the per-digit loop is the gate: the smallest loop containing a digit test must fit MaxLines at every
# 16-byte placement. The legacy head-to-';' block is then reported only (in the restructured loop it spans the first-digit
# load and the inner loop, which is not a per-character path).
$digitLoop = $loops | Sort-Object bytes | Select-Object -First 1
$robustFail = $RequireRobust -and (-not $digitLoop -or $digitLoop.worst -gt $MaxLines)
Write-Output "${tag}: digit-test loops: $(if ($robust) { $robust } else { 'none found' })"

if ($null -eq $blockStart) {
    Write-Output ("${Dll}: $(if ($robustFail) { 'error' } else { 'warning' }) ${tag}: CSI parameter block not found in ProcessString (RVA 0x{0:x}); update the signature in Test-VtHotPathLayout.ps1. Legacy layout not checked." -f $rva)
    exit $(if ($robustFail) { 1 } else { 0 })
}
$lines = [math]::Floor($blockEnd / 64) - [math]::Floor($blockStart / 64) + 1
$blockWorst = (0..3 | ForEach-Object { $s = [uint64](16 * $_); [math]::Floor(($blockEnd + $s) / 64) - [math]::Floor(($blockStart + $s) / 64) + 1 } | Measure-Object -Maximum).Maximum
$msg = 'ProcessString RVA 0x{0:x} (mod64 {1}); CSI parameter block +0x{2:x}..+0x{3:x} ({5} B) spans {4} cache line(s), worst {6} over 16-byte placements' -f $rva, ($rva % 64), ($blockStart - $start), ($blockEnd - $start), $lines, ($blockEnd - $blockStart + 1), $blockWorst
$legacyFail = -not $RequireRobust -and $lines -gt $MaxLines
if ($legacyFail -or $robustFail) {
    $why = if ($robustFail) { "the digit-run loop $(if ($digitLoop) { '({0} B) spans {1} lines at some 16-byte placement' -f $digitLoop.bytes, $digitLoop.worst } else { 'was not found' }); keep it small (see the CSI fast path in StateMachine::ProcessString)" } else { 'Adjust src\cascadia\TerminalControl\dll\TerminalControl.order so the block doesn''t straddle an extra line' }
    Write-Output "${Dll}: error ${tag}: $msg (max $MaxLines). $why."
    exit 1
}
Write-Output "${tag}: $msg"
